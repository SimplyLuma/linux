// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2011-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2018, Linaro Limited

#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/jiffies.h>
#include <linux/soc/qcom/apr.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include "q6core.h"
#include "q6dsp-errno.h"

#define ADSP_STATE_READY_TIMEOUT_MS    3000
#define Q6_READY_TIMEOUT_MS 100
#define AVCS_CMD_ADSP_EVENT_GET_STATE		0x0001290C
#define AVCS_CMDRSP_ADSP_EVENT_GET_STATE	0x0001290D
#define AVCS_GET_VERSIONS       0x00012905
#define AVCS_GET_VERSIONS_RSP   0x00012906
/*
 * Ask the DSP to load the modules a topology needs.
 *
 * The vendor's own topologies (the in-call injection uses 0x10000018) are not
 * built into the DSP: they are described in the vendor's ACDB and their code
 * lives in .so files the DSP loads on demand. Without that, asking for one of
 * them gets ADSP_EUNSUPPORTED, which is exactly what we see. This is the
 * cheapest way to find out whether the DSP can bring them up on its own.
 */
#define AVCS_CMD_LOAD_TOPO_MODULES	0x0001296C
#define AVCS_CMD_UNLOAD_TOPO_MODULES	0x0001296D

#define AVCS_CMD_GET_FWK_VERSION	0x001292c
#define AVCS_CMDRSP_GET_FWK_VERSION	0x001292d

/*
 * Custom topologies: the vendor's voice and audio topologies are not built
 * into the DSP, they are described in a blob its ACDB carries
 * (CORE_CUSTOM_TOPOLOGIES) that has to be registered before any session asks
 * for one of those topology IDs. Downstream does it as soon as the ACDB
 * loader hands the blob over: map it into the DSP, deregister whatever was
 * there, register it.
 */
#define AVCS_CMD_REGISTER_TOPOLOGIES		0x00012923
#define AVCS_CMD_SHARED_MEM_MAP_REGIONS		0x00012924
#define AVCS_CMDRSP_SHARED_MEM_MAP_REGIONS	0x00012925
#define AVCS_CMD_SHARED_MEM_UNMAP_REGIONS	0x00012926
#define AVCS_CMD_DEREGISTER_TOPOLOGIES		0x0001292a
#define AVCS_MODE_DEREGISTER_ALL_CUSTOM_TOPOLOGIES	2
#define ADSP_MEMORY_MAP_SHMEM8_4K_POOL		3
#define Q6CORE_CMD_TIMEOUT_MS			1000
#define Q6CORE_SID_MASK				0xF

struct avcs_cmd_shared_mem_map_regions {
	struct apr_hdr hdr;
	u16 mem_pool_id;
	u16 num_regions;
	u32 property_flag;
	u32 shm_addr_lsw;
	u32 shm_addr_msw;
	u32 mem_size_bytes;
} __packed;

struct avcs_cmd_shared_mem_unmap_regions {
	struct apr_hdr hdr;
	u32 mem_map_handle;
} __packed;

struct avcs_cmd_register_topologies {
	struct apr_hdr hdr;
	u32 payload_addr_lsw;
	u32 payload_addr_msw;
	u32 mem_map_handle;
	u32 payload_size;
} __packed;

struct avcs_cmd_deregister_topologies {
	struct apr_hdr hdr;
	u32 payload_addr_lsw;
	u32 payload_addr_msw;
	u32 mem_map_handle;
	u32 payload_size;
	u32 mode;
} __packed;

struct avcs_svc_info {
	uint32_t service_id;
	uint32_t version;
} __packed;

struct avcs_cmdrsp_get_version {
	uint32_t build_id;
	uint32_t num_services;
	struct avcs_svc_info svc_api_info[];
} __packed;

/* for ADSP2.8 and above */
struct avcs_svc_api_info {
	uint32_t service_id;
	uint32_t api_version;
	uint32_t api_branch_version;
} __packed;

struct avcs_cmdrsp_get_fwk_version {
	uint32_t build_major_version;
	uint32_t build_minor_version;
	uint32_t build_branch_version;
	uint32_t build_subbranch_version;
	uint32_t num_services;
	struct avcs_svc_api_info svc_api_info[];
} __packed;

struct q6core {
	struct apr_device *adev;
	wait_queue_head_t wait;
	uint32_t avcs_state;
	struct mutex lock;
	bool resp_received;
	uint32_t num_services;
	struct avcs_cmdrsp_get_fwk_version *fwk_version;
	struct avcs_cmdrsp_get_version *svc_version;
	bool fwk_version_supported;
	bool get_state_supported;
	bool get_version_supported;
	bool is_version_requested;

	/* custom topologies registered with the DSP */
	bool cmd_done;
	int cmd_status;
	u32 cmd_map_handle;
	struct device *top_dev;
	void *top_buf;
	dma_addr_t top_dma;
	size_t top_size;
	u32 top_map_handle;
};

static struct q6core *g_core;

static int q6core_callback(struct apr_device *adev, const struct apr_resp_pkt *data)
{
	struct q6core *core = dev_get_drvdata(&adev->dev);
	const struct aprv2_ibasic_rsp_result_t *result;
	const struct apr_hdr *hdr = &data->hdr;

	result = data->payload;
	switch (hdr->opcode) {
	case APR_BASIC_RSP_RESULT:{
		result = data->payload;
		switch (result->opcode) {
		case AVCS_GET_VERSIONS:
			if (result->status == ADSP_EUNSUPPORTED)
				core->get_version_supported = false;
			core->resp_received = true;
			break;
		case AVCS_CMD_GET_FWK_VERSION:
			if (result->status == ADSP_EUNSUPPORTED)
				core->fwk_version_supported = false;
			core->resp_received = true;
			break;
		case AVCS_CMD_LOAD_TOPO_MODULES:
		case AVCS_CMD_UNLOAD_TOPO_MODULES:
			dev_info(&adev->dev, "load topo modules: status %d\n",
				 result->status);
			core->resp_received = true;
			wake_up(&core->wait);
			break;
		case AVCS_CMD_SHARED_MEM_MAP_REGIONS:
		case AVCS_CMD_SHARED_MEM_UNMAP_REGIONS:
		case AVCS_CMD_REGISTER_TOPOLOGIES:
		case AVCS_CMD_DEREGISTER_TOPOLOGIES:
			dev_info(&adev->dev, "cmd %#x: status %d\n",
				 result->opcode, result->status);
			core->cmd_status = result->status;
			core->cmd_done = true;
			wake_up(&core->wait);
			break;
		case AVCS_CMD_ADSP_EVENT_GET_STATE:
			if (result->status == ADSP_EUNSUPPORTED)
				core->get_state_supported = false;
			core->resp_received = true;
			break;
		}
		break;
	}
	case AVCS_CMDRSP_GET_FWK_VERSION: {
		struct avcs_cmdrsp_get_fwk_version *fwk;

		fwk = data->payload;

		core->fwk_version = kmemdup(data->payload,
					    struct_size(fwk, svc_api_info,
							fwk->num_services),
					    GFP_ATOMIC);
		if (!core->fwk_version)
			return -ENOMEM;

		core->fwk_version_supported = true;
		core->resp_received = true;

		break;
	}
	case AVCS_GET_VERSIONS_RSP: {
		struct avcs_cmdrsp_get_version *v;

		v = data->payload;

		core->svc_version = kmemdup(data->payload,
					    struct_size(v, svc_api_info,
							v->num_services),
					    GFP_ATOMIC);
		if (!core->svc_version)
			return -ENOMEM;

		core->get_version_supported = true;
		core->resp_received = true;

		break;
	}
	case AVCS_CMDRSP_SHARED_MEM_MAP_REGIONS: {
		const u32 *handle = data->payload;

		core->cmd_map_handle = data->payload_size >= sizeof(*handle) ?
				       *handle : 0;
		core->cmd_status = 0;
		core->cmd_done = true;
		wake_up(&core->wait);
		break;
	}
	case AVCS_CMDRSP_ADSP_EVENT_GET_STATE:
		core->get_state_supported = true;
		core->avcs_state = result->opcode;

		core->resp_received = true;
		break;
	default:
		dev_err(&adev->dev, "Message id from adsp core svc: 0x%x\n",
			hdr->opcode);
		break;
	}

	if (core->resp_received)
		wake_up(&core->wait);

	return 0;
}

static int q6core_get_fwk_versions(struct q6core *core)
{
	struct apr_device *adev = core->adev;
	struct apr_pkt pkt;
	int rc;

	pkt.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				      APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	pkt.hdr.pkt_size = APR_HDR_SIZE;
	pkt.hdr.opcode = AVCS_CMD_GET_FWK_VERSION;

	rc = apr_send_pkt(adev, &pkt);
	if (rc < 0)
		return rc;

	rc = wait_event_timeout(core->wait, (core->resp_received),
				msecs_to_jiffies(Q6_READY_TIMEOUT_MS));
	if (rc > 0 && core->resp_received) {
		core->resp_received = false;

		if (!core->fwk_version_supported)
			return -ENOTSUPP;
		else
			return 0;
	}


	return rc;
}

/*
 * Written to by hand (/sys/module/q6core/parameters/load_topology) to ask the
 * DSP for a topology's modules and see what it answers.
 */
static struct q6core *q6core_dev;

static int q6core_load_topo_modules(uint32_t topology_id, bool load)
{
	struct q6core *core = q6core_dev;
	struct {
		struct apr_hdr hdr;
		u32 topology_id;
	} __packed pkt;
	int rc;

	if (!core)
		return -ENODEV;

	memset(&pkt, 0, sizeof(pkt));
	pkt.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					  APR_HDR_LEN(APR_HDR_SIZE),
					  APR_PKT_VER);
	pkt.hdr.pkt_size = sizeof(pkt);
	pkt.hdr.opcode = load ? AVCS_CMD_LOAD_TOPO_MODULES
			      : AVCS_CMD_UNLOAD_TOPO_MODULES;
	pkt.topology_id = topology_id;

	mutex_lock(&core->lock);
	core->resp_received = false;
	rc = apr_send_pkt(core->adev, (struct apr_pkt *)&pkt);
	if (rc >= 0)
		rc = wait_event_timeout(core->wait, core->resp_received,
					msecs_to_jiffies(Q6_READY_TIMEOUT_MS));
	mutex_unlock(&core->lock);

	dev_info(&core->adev->dev, "%s topology %#x: %d\n",
		 load ? "load" : "unload", topology_id, rc);

	return rc > 0 ? 0 : -ETIMEDOUT;
}

static int q6core_set_load_topology(const char *val,
				    const struct kernel_param *kp)
{
	uint32_t id;
	int rc;

	rc = kstrtou32(val, 0, &id);
	if (rc)
		return rc;

	return q6core_load_topo_modules(id, true);
}

static const struct kernel_param_ops q6core_load_topology_ops = {
	.set = q6core_set_load_topology,
};

module_param_cb(load_topology, &q6core_load_topology_ops, NULL, 0200);
MODULE_PARM_DESC(load_topology, "ask the DSP to load a topology's modules");

static int q6core_send_wait(struct q6core *core, struct apr_pkt *pkt)
{
	int rc;

	core->cmd_done = false;
	core->cmd_status = 0;
	rc = apr_send_pkt(core->adev, pkt);
	if (rc < 0)
		return rc;

	rc = wait_event_timeout(core->wait, core->cmd_done,
				msecs_to_jiffies(Q6CORE_CMD_TIMEOUT_MS));
	if (!rc)
		return -ETIMEDOUT;

	/* the raw ADSP_E* status is already in the log, from the callback */
	return core->cmd_status ? -EIO : 0;
}

static void q6core_init_hdr(struct apr_hdr *hdr, size_t size, u32 opcode)
{
	hdr->hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				       APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	hdr->pkt_size = size;
	hdr->opcode = opcode;
}

/*
 * The DSP can only reach memory through the audio SMMU context that q6asm-dai
 * uses for its buffers, and it wants the stream ID in the upper 32 bits of the
 * address, exactly as q6asm-dai builds prtd->phys.
 */
static struct device *q6core_find_dma_dev(int *sid)
{
	struct of_phandle_args args;
	struct platform_device *pdev;
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "qcom,q6asm-dais");
	if (!np)
		return NULL;

	if (of_parse_phandle_with_fixed_args(np, "iommus", 1, 0, &args)) {
		*sid = -1;
	} else {
		*sid = args.args[0] & Q6CORE_SID_MASK;
		of_node_put(args.np);
	}

	pdev = of_find_device_by_node(np);
	of_node_put(np);

	return pdev ? &pdev->dev : NULL;
}

static void q6core_release_custom_topologies(struct q6core *core)
{
	struct avcs_cmd_deregister_topologies dereg = {};
	struct avcs_cmd_shared_mem_unmap_regions unmap = {};
	int rc;

	if (!core->top_buf)
		return;

	q6core_init_hdr(&dereg.hdr, sizeof(dereg), AVCS_CMD_DEREGISTER_TOPOLOGIES);
	dereg.mode = AVCS_MODE_DEREGISTER_ALL_CUSTOM_TOPOLOGIES;
	rc = q6core_send_wait(core, (struct apr_pkt *)&dereg);
	if (rc)
		dev_warn(&core->adev->dev, "deregister topologies: %d\n", rc);

	if (core->top_map_handle) {
		q6core_init_hdr(&unmap.hdr, sizeof(unmap),
				AVCS_CMD_SHARED_MEM_UNMAP_REGIONS);
		unmap.mem_map_handle = core->top_map_handle;
		rc = q6core_send_wait(core, (struct apr_pkt *)&unmap);
		if (rc)
			dev_warn(&core->adev->dev, "unmap topologies: %d\n", rc);
	}

	dma_free_coherent(core->top_dev, core->top_size, core->top_buf,
			  core->top_dma);
	put_device(core->top_dev);
	core->top_dev = NULL;
	core->top_buf = NULL;
	core->top_map_handle = 0;
}

static int q6core_register_custom_topologies(struct q6core *core,
					     const char *name)
{
	struct avcs_cmd_shared_mem_map_regions map = {};
	struct avcs_cmd_register_topologies reg = {};
	struct avcs_cmd_deregister_topologies dereg = {};
	const struct firmware *fw;
	u64 dsp_addr;
	int sid, rc;

	rc = request_firmware(&fw, name, &core->adev->dev);
	if (rc)
		return rc;

	q6core_release_custom_topologies(core);

	/* as downstream: start from a clean slate */
	q6core_init_hdr(&dereg.hdr, sizeof(dereg), AVCS_CMD_DEREGISTER_TOPOLOGIES);
	dereg.mode = AVCS_MODE_DEREGISTER_ALL_CUSTOM_TOPOLOGIES;
	rc = q6core_send_wait(core, (struct apr_pkt *)&dereg);
	if (rc)
		dev_info(&core->adev->dev, "initial deregister: %d\n", rc);

	core->top_dev = q6core_find_dma_dev(&sid);
	if (!core->top_dev) {
		rc = -ENODEV;
		goto out_fw;
	}

	core->top_size = PAGE_ALIGN(fw->size);
	core->top_buf = dma_alloc_coherent(core->top_dev, core->top_size,
					   &core->top_dma, GFP_KERNEL);
	if (!core->top_buf) {
		put_device(core->top_dev);
		core->top_dev = NULL;
		rc = -ENOMEM;
		goto out_fw;
	}
	memcpy(core->top_buf, fw->data, fw->size);

	dsp_addr = core->top_dma;
	if (sid >= 0)
		dsp_addr |= (u64)sid << 32;

	q6core_init_hdr(&map.hdr, sizeof(map), AVCS_CMD_SHARED_MEM_MAP_REGIONS);
	map.mem_pool_id = ADSP_MEMORY_MAP_SHMEM8_4K_POOL;
	map.num_regions = 1;
	map.shm_addr_lsw = lower_32_bits(dsp_addr);
	map.shm_addr_msw = upper_32_bits(dsp_addr);
	map.mem_size_bytes = core->top_size;
	core->cmd_map_handle = 0;
	rc = q6core_send_wait(core, (struct apr_pkt *)&map);
	if (!rc && !core->cmd_map_handle)
		rc = -EIO;
	if (rc) {
		dev_err(&core->adev->dev, "map topologies (%#llx, %zu): %d\n",
			dsp_addr, core->top_size, rc);
		goto out_free;
	}
	core->top_map_handle = core->cmd_map_handle;

	q6core_init_hdr(&reg.hdr, sizeof(reg), AVCS_CMD_REGISTER_TOPOLOGIES);
	reg.payload_addr_lsw = lower_32_bits(dsp_addr);
	reg.payload_addr_msw = upper_32_bits(dsp_addr);
	reg.mem_map_handle = core->top_map_handle;
	reg.payload_size = fw->size;
	rc = q6core_send_wait(core, (struct apr_pkt *)&reg);
	dev_info(&core->adev->dev,
		 "register custom topologies %s (%zu bytes, sid %d, handle %#x): %d\n",
		 name, fw->size, sid, core->top_map_handle, rc);
	if (rc)
		goto out_free;

	release_firmware(fw);
	return 0;

out_free:
	q6core_release_custom_topologies(core);
out_fw:
	release_firmware(fw);
	return rc;
}

static int q6core_set_custom_topologies(const char *val,
					const struct kernel_param *kp)
{
	struct q6core *core = q6core_dev;
	char name[128];
	int rc;

	if (!core)
		return -ENODEV;

	strscpy(name, val, sizeof(name));
	strim(name);

	mutex_lock(&core->lock);
	if (!name[0] || !strcmp(name, "0")) {
		q6core_release_custom_topologies(core);
		rc = 0;
	} else {
		rc = q6core_register_custom_topologies(core, name);
	}
	mutex_unlock(&core->lock);

	return rc;
}

static const struct kernel_param_ops q6core_custom_topologies_ops = {
	.set = q6core_set_custom_topologies,
};

module_param_cb(custom_topologies, &q6core_custom_topologies_ops, NULL, 0200);
MODULE_PARM_DESC(custom_topologies,
		 "firmware file with the vendor's custom topologies to register with the DSP (0 releases them)");

static int q6core_get_svc_versions(struct q6core *core)
{
	struct apr_device *adev = core->adev;
	struct apr_pkt pkt;
	int rc;

	pkt.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				      APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	pkt.hdr.pkt_size = APR_HDR_SIZE;
	pkt.hdr.opcode = AVCS_GET_VERSIONS;

	rc = apr_send_pkt(adev, &pkt);
	if (rc < 0)
		return rc;

	rc = wait_event_timeout(core->wait, (core->resp_received),
				msecs_to_jiffies(Q6_READY_TIMEOUT_MS));
	if (rc > 0 && core->resp_received) {
		core->resp_received = false;
		return 0;
	}

	return rc;
}

static bool __q6core_is_adsp_ready(struct q6core *core)
{
	struct apr_device *adev = core->adev;
	struct apr_pkt pkt;
	int rc;

	core->get_state_supported = false;

	pkt.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				      APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	pkt.hdr.pkt_size = APR_HDR_SIZE;
	pkt.hdr.opcode = AVCS_CMD_ADSP_EVENT_GET_STATE;

	rc = apr_send_pkt(adev, &pkt);
	if (rc < 0)
		return false;

	rc = wait_event_timeout(core->wait, (core->resp_received),
				msecs_to_jiffies(Q6_READY_TIMEOUT_MS));
	if (rc > 0 && core->resp_received) {
		core->resp_received = false;

		if (core->avcs_state)
			return true;
	}

	/* assume that the adsp is up if we not support this command */
	if (!core->get_state_supported)
		return true;

	return false;
}

/**
 * q6core_get_svc_api_info() - Get version number of a service.
 *
 * @svc_id: service id of the service.
 * @ainfo: Valid struct pointer to fill svc api information.
 *
 * Return: zero on success and error code on failure or unsupported
 */
int q6core_get_svc_api_info(int svc_id, struct q6core_svc_api_info *ainfo)
{
	int i;
	int ret = -ENOTSUPP;

	if (!g_core || !ainfo)
		return 0;

	mutex_lock(&g_core->lock);
	if (!g_core->is_version_requested) {
		if (q6core_get_fwk_versions(g_core) == -ENOTSUPP)
			q6core_get_svc_versions(g_core);
		g_core->is_version_requested = true;
	}

	if (g_core->fwk_version_supported) {
		for (i = 0; i < g_core->fwk_version->num_services; i++) {
			struct avcs_svc_api_info *info;

			info = &g_core->fwk_version->svc_api_info[i];
			if (svc_id != info->service_id)
				continue;

			ainfo->api_version = info->api_version;
			ainfo->api_branch_version = info->api_branch_version;
			ret = 0;
			break;
		}
	} else if (g_core->get_version_supported) {
		for (i = 0; i < g_core->svc_version->num_services; i++) {
			struct avcs_svc_info *info;

			info = &g_core->svc_version->svc_api_info[i];
			if (svc_id != info->service_id)
				continue;

			ainfo->api_version = info->version;
			ainfo->api_branch_version = 0;
			ret = 0;
			break;
		}
	}

	mutex_unlock(&g_core->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(q6core_get_svc_api_info);

/**
 * q6core_is_adsp_ready() - Get status of adsp
 *
 * Return: Will be an true if adsp is ready and false if not.
 */
bool q6core_is_adsp_ready(void)
{
	unsigned long  timeout;
	bool ret = false;

	if (!g_core)
		return false;

	mutex_lock(&g_core->lock);
	timeout = jiffies + msecs_to_jiffies(ADSP_STATE_READY_TIMEOUT_MS);
	for (;;) {
		if (__q6core_is_adsp_ready(g_core)) {
			ret = true;
			break;
		}

		if (!time_after(timeout, jiffies)) {
			ret = false;
			break;
		}
	}

	mutex_unlock(&g_core->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(q6core_is_adsp_ready);

static int q6core_probe(struct apr_device *adev)
{
	g_core = kzalloc_obj(*g_core);
	if (!g_core)
		return -ENOMEM;

	dev_set_drvdata(&adev->dev, g_core);

	mutex_init(&g_core->lock);
	g_core->adev = adev;
	init_waitqueue_head(&g_core->wait);
	q6core_dev = g_core;
	return 0;
}

static void q6core_exit(struct apr_device *adev)
{
	struct q6core *core = dev_get_drvdata(&adev->dev);

	mutex_lock(&core->lock);
	q6core_release_custom_topologies(core);
	mutex_unlock(&core->lock);

	q6core_dev = NULL;

	if (core->fwk_version_supported)
		kfree(core->fwk_version);
	if (core->get_version_supported)
		kfree(core->svc_version);

	g_core = NULL;
	kfree(core);
}

#ifdef CONFIG_OF
static const struct of_device_id q6core_device_id[]  = {
	{ .compatible = "qcom,q6core" },
	{},
};
MODULE_DEVICE_TABLE(of, q6core_device_id);
#endif

static struct apr_driver qcom_q6core_driver = {
	.probe = q6core_probe,
	.remove = q6core_exit,
	.callback = q6core_callback,
	.driver = {
		.name = "qcom-q6core",
		.of_match_table = of_match_ptr(q6core_device_id),
	},
};

module_apr_driver(qcom_q6core_driver);
MODULE_DESCRIPTION("q6 core");
MODULE_LICENSE("GPL v2");
