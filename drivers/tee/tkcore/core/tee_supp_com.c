// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2018 TrustKernel Incorporated
 * All Rights Reserved.
 */

#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/mutex.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/anon_inodes.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/device.h>
#include <linux/dma-buf.h>

#include <linux/tee_tkcore.h>
#include "tee_shm.h"
#include "tee_supp_com.h"

/* The caller holds rpc->lock */
static void tee_supp_finish(struct tee_rpc *rpc, enum teec_rpc_result res)
{
	rpc->state = TEE_RPC_NONE;
	rpc->res = res;
	complete(&rpc->done);
}

/*
 * Pass a request of the TEE to the helper and wait for the reply. The TEE
 * call that made the request goes on in any case; when there is no reply, the
 * TEE gets an error.
 *
 * When the reply brings a TA, the caller gets a reference to its buffer in
 * @ta, and has to keep it until the TEE has finished with the buffer.
 */
enum teec_rpc_result tee_supp_invoke(struct tee *tee,
				     struct tee_rpc_invoke *inv,
				     struct dma_buf **ta)
{
	struct tee_rpc *rpc = tee->rpc;
	enum teec_rpc_result res = TEEC_RPC_FAIL;

	if (mutex_lock_killable(&rpc->request_mutex))
		return res;

	mutex_lock(&rpc->lock);
	if (!rpc->used) {
		pr_err("teed not ready. id=0x%x\n", inv->cmd);
		goto out;
	}

	rpc->request = *inv;
	rpc->state = TEE_RPC_POSTED;
	reinit_completion(&rpc->done);
	wake_up_interruptible(&rpc->posted);
	mutex_unlock(&rpc->lock);

	if (wait_for_completion_killable(&rpc->done)) {
		mutex_lock(&rpc->lock);
		if (rpc->state == TEE_RPC_POSTED) {
			/* Nobody has seen it, so it can be taken back */
			rpc->state = TEE_RPC_NONE;
			goto out;
		}
		mutex_unlock(&rpc->lock);

		/* The helper replies, or goes away */
		wait_for_completion(&rpc->done);
	}

	mutex_lock(&rpc->lock);
	res = rpc->res;
	if (res == TEEC_RPC_OK) {
		*inv = rpc->reply;
		*ta = rpc->ta;
		rpc->ta = NULL;
	}
out:
	mutex_unlock(&rpc->lock);
	mutex_unlock(&rpc->request_mutex);

	return res;
}
EXPORT_SYMBOL(tee_supp_invoke);

enum teec_rpc_result tee_supp_cmd(struct tee *tee,
			uint32_t id, void *data, size_t datalen)
{
	enum teec_rpc_result res = TEEC_RPC_FAIL;
	size_t size;

	switch (id) {
	case TEE_RPC_ICMD_ALLOCATE:
		{
			struct tee_rpc_alloc *alloc;
			struct tee_shm *shmint;
			uint16_t name;

			alloc = (struct tee_rpc_alloc *)data;
			size = alloc->size;
			name = alloc->named_shm;
			memset(alloc, 0, sizeof(struct tee_rpc_alloc));
			shmint = tee_shm_alloc_from_rpc(tee, size, name, 0U);
			if (IS_ERR_OR_NULL(shmint))
				break;

			alloc->size = size;
			alloc->data = (void *) (unsigned long)
				shmint->static_shm.paddr;
			alloc->shm = shmint;
			res = TEEC_RPC_OK;

			break;
		}
	case TEE_RPC_ICMD_FREE:
		{
			struct tee_rpc_free *free;

			free = (struct tee_rpc_free *)data;
			tee_shm_free_from_rpc(free->shm);
			res = TEEC_RPC_OK;
			break;
		}
	default:
		/* not supported */
		break;
	}

	return res;
}
EXPORT_SYMBOL(tee_supp_cmd);

/* Called when the admin device is opened */
int tee_supp_attach(struct tee *tee)
{
	struct tee_rpc *rpc = tee->rpc;

	guard(mutex)(&rpc->lock);

	if (rpc->used)
		return -EBUSY;
	rpc->used = true;

	return 0;
}

/* Called when the admin device is closed, also because the helper died */
void tee_supp_detach(struct tee *tee)
{
	struct tee_rpc *rpc = tee->rpc;

	guard(mutex)(&rpc->lock);

	rpc->used = false;
	if (rpc->state != TEE_RPC_NONE)
		tee_supp_finish(rpc, TEEC_RPC_FAIL);
}

ssize_t tee_supp_read(struct file *filp, char __user *buffer,
		size_t length, loff_t *offset)
{
	struct tee_context *ctx = filp->private_data;
	struct tee_rpc *rpc = ctx->tee->rpc;
	size_t len;

	mutex_lock(&rpc->lock);
	while (rpc->state != TEE_RPC_POSTED) {
		mutex_unlock(&rpc->lock);
		if (wait_event_interruptible(rpc->posted,
				READ_ONCE(rpc->state) == TEE_RPC_POSTED))
			return -ERESTARTSYS;
		mutex_lock(&rpc->lock);
	}

	len = offsetof(struct tee_rpc_invoke, cmds[rpc->request.nbr_bf]);
	if (length < len || copy_to_user(buffer, &rpc->request, len)) {
		/* it can be read again */
		mutex_unlock(&rpc->lock);
		return -EINVAL;
	}

	WRITE_ONCE(rpc->state, TEE_RPC_TAKEN);
	mutex_unlock(&rpc->lock);

	return len;
}

/*
 * Turn an address in one of our buffers into what the TEE understands. With
 * @keep, take a reference to the buffer: the mapping and the descriptor of the
 * helper are gone when it dies.
 */
static int tee_supp_translate_buffer(struct tee *tee, struct tee_rpc_cmd *cmd,
				     struct dma_buf **keep)
{
	unsigned long addr = (unsigned long) cmd->buffer;
	struct vm_area_struct *vma;
	struct tee_shm *shm;
	size_t offset;
	int ret = -EINVAL;

	mmap_read_lock(current->mm);

	vma = vma_lookup(current->mm, addr);
	shm = vma ? tee_shm_from_vma(vma, addr, &offset) : NULL;
	if (shm && shm->tee == tee && offset < shm->size_alloc &&
	    cmd->size <= shm->size_alloc - offset) {
		cmd->buffer = (void *) (unsigned long)
			(shm->static_shm.paddr + offset);
		if (keep) {
			*keep = vma->vm_file->private_data;
			get_dma_buf(*keep);
		}
		ret = 0;
	}

	mmap_read_unlock(current->mm);

	return ret;
}

/*
 * Check the reply against the request, which tells what is a buffer. The
 * helper leaves the address out when it does not hand over a new buffer.
 *
 * The TEE reads a TA from the buffer of the helper after the reply. It only
 * does so when the result is a success.
 */
static int tee_supp_translate(struct tee *tee, struct tee_rpc_invoke *reply)
{
	struct tee_rpc *rpc = tee->rpc;
	const struct tee_rpc_invoke *request = &rpc->request;
	bool ta = request->cmd == TEE_RPC_LOAD_TA && reply->res == TEEC_SUCCESS;
	uint32_t i;
	int ret;

	for (i = 0; i < request->nbr_bf; i++) {
		struct tee_rpc_cmd *cmd = &reply->cmds[i];
		uint32_t type = request->cmds[i].type;

		if (!(type & TEE_RPC_BUFFER)) {
			cmd->buffer = NULL;
		} else if (type != TEE_RPC_BUFFER) {
			/* a named buffer; the TEE keeps the one it has */
			cmd->buffer = request->cmds[i].buffer;
		} else if (cmd->buffer) {
			/* the TEE left the address empty for the new one */
			bool keep = ta && !request->cmds[i].buffer && !rpc->ta;

			ret = tee_supp_translate_buffer(tee, cmd,
							keep ? &rpc->ta : NULL);
			if (ret)
				return ret;
		}
	}

	return 0;
}

ssize_t tee_supp_write(struct file *filp, const char __user *buffer,
		size_t length, loff_t *offset)
{
	struct tee_context *ctx = filp->private_data;
	struct tee_rpc *rpc = ctx->tee->rpc;
	struct tee_rpc_invoke reply = { };
	int ret;

	if (length == 0)
		return 0;

	if (length > sizeof(reply))
		return -EINVAL;

	ret = copy_from_user(&reply, buffer, length) ? -EINVAL : 0;
	if (!ret && reply.nbr_bf > TEE_RPC_BUFFER_NUMBER)
		ret = -EINVAL;

	guard(mutex)(&rpc->lock);

	/* Only the reply to a request that has been read is expected */
	if (rpc->state != TEE_RPC_TAKEN)
		return -EINVAL;

	if (!ret)
		ret = tee_supp_translate(ctx->tee, &reply);

	if (!ret)
		rpc->reply = reply;
	if (ret && rpc->ta) {
		dma_buf_put(rpc->ta);
		rpc->ta = NULL;
	}
	tee_supp_finish(rpc, ret ? TEEC_RPC_FAIL : TEEC_RPC_OK);

	return ret ?: length;
}

int tee_supp_init(struct tee *tee)
{
	struct tee_rpc *rpc;

	rpc = devm_kzalloc(tee->dev, sizeof(struct tee_rpc), GFP_KERNEL);
	if (rpc == NULL)
		return -ENOMEM;

	mutex_init(&rpc->request_mutex);
	mutex_init(&rpc->lock);
	init_waitqueue_head(&rpc->posted);
	init_completion(&rpc->done);
	tee->rpc = rpc;

	return 0;
}

void tee_supp_deinit(struct tee *tee)
{
	devm_kfree(tee->dev, tee->rpc);
	tee->rpc = NULL;
}
