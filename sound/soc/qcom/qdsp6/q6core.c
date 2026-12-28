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
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/stdarg.h>
#include <linux/soc/qcom/apr.h>
#include <linux/rpmsg.h>
#include "q6core.h"
#include "q6dsp-errno.h"

static void ct_log(const char *fmt, ...)
{
	struct file *lf;
	va_list ap;
	char buf[192];
	loff_t pos;
	int off, n;

	off = snprintf(buf, sizeof(buf), "[%llu] ", (unsigned long long)jiffies_64);
	va_start(ap, fmt);
	n = vsnprintf(buf + off, sizeof(buf) - off, fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if (n > (int)sizeof(buf) - off - 1)
		n = (int)sizeof(buf) - off - 1;
	lf = filp_open("/var/lib/luma-bringup/calboot/core-topo-early.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (IS_ERR(lf))
		return;
	pos = i_size_read(file_inode(lf));
	kernel_write(lf, buf, off + n, &pos);
	vfs_fsync(lf, 0);
	filp_close(lf, NULL);
	pr_info("%s", buf);
}



#define ADSP_STATE_READY_TIMEOUT_MS    3000
#define Q6_READY_TIMEOUT_MS 100
#define AVCS_CMD_ADSP_EVENT_GET_STATE		0x0001290C
#define AVCS_CMDRSP_ADSP_EVENT_GET_STATE	0x0001290D
#define AVCS_GET_VERSIONS       0x00012905
#define AVCS_GET_VERSIONS_RSP   0x00012906
#define AVCS_CMD_GET_FWK_VERSION	0x001292c
#define AVCS_CMDRSP_GET_FWK_VERSION	0x001292d
#define AVCS_CMD_REGISTER_TOPOLOGIES		0x00012923
#define AVCS_CMD_DEREGISTER_TOPOLOGIES	0x0001292a
#define AVCS_MODE_DEREGISTER_ALL_CUSTOM_TOPOLOGIES	2
#define AVCS_CMD_SHARED_MEM_MAP_REGIONS	0x00012924
#define AVCS_CMDRSP_SHARED_MEM_MAP_REGIONS	0x00012925
#define AVCS_CMD_SHARED_MEM_UNMAP_REGIONS	0x00012926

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

struct avcs_cmd_register_topologies {
	struct apr_hdr hdr;
	uint32_t payload_addr_lsw;
	uint32_t payload_addr_msw;
	uint32_t mem_map_handle;
	uint32_t payload_size;
} __packed;

struct avcs_cmd_deregister_topologies {
	struct apr_hdr hdr;
	uint32_t payload_addr_lsw;
	uint32_t payload_addr_msw;
	uint32_t mem_map_handle;
	uint32_t payload_size;
	uint32_t mode;
} __packed;

struct avs_cmd_shared_mem_map_regions {
	struct apr_hdr hdr;
	uint16_t mem_pool_id;
	uint16_t num_regions;
	uint32_t property_flag;
} __packed;

struct avs_shared_map_region_payload {
	uint32_t shm_addr_lsw;
	uint32_t shm_addr_msw;
	uint32_t mem_size_bytes;
} __packed;

struct avs_cmd_shared_mem_unmap_regions {
	struct apr_hdr hdr;
	uint32_t mem_map_handle;
} __packed;


struct q6core {
	struct apr_device *adev;
	wait_queue_head_t wait;
	uint32_t avcs_state;
	uint32_t topo_status;
	uint32_t mem_map_handle;
	struct mutex lock;
	bool resp_received;
	uint32_t num_services;
	struct avcs_cmdrsp_get_fwk_version *fwk_version;
	struct avcs_cmdrsp_get_version *svc_version;
	bool fwk_version_supported;
	bool get_state_supported;
	bool get_version_supported;
	bool is_version_requested;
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
		case AVCS_CMD_ADSP_EVENT_GET_STATE:
			if (result->status == ADSP_EUNSUPPORTED)
				core->get_state_supported = false;
			break;
		case AVCS_CMD_REGISTER_TOPOLOGIES:
		case AVCS_CMD_DEREGISTER_TOPOLOGIES:
		case AVCS_CMD_SHARED_MEM_MAP_REGIONS:
		case AVCS_CMD_SHARED_MEM_UNMAP_REGIONS:
			core->topo_status = result->status;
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
	case AVCS_CMDRSP_ADSP_EVENT_GET_STATE:
		core->get_state_supported = true;
		core->avcs_state = result->opcode;

		core->resp_received = true;
		break;
	case AVCS_CMDRSP_SHARED_MEM_MAP_REGIONS: {
		const uint32_t *p1 = data->payload;

		core->mem_map_handle = p1[0];
		core->resp_received = true;
		break;
	}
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

static int q6core_map_mem_locked(struct q6core *core, phys_addr_t pa,
			 uint32_t size, uint32_t *map_handle)
{
	struct {
		struct avs_cmd_shared_mem_map_regions map;
		struct avs_shared_map_region_payload region;
	} __packed cmd;
	int rc;

	memset(&cmd, 0, sizeof(cmd));
	cmd.map.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					 APR_HDR_LEN(APR_HDR_SIZE),
					 APR_PKT_VER);
	cmd.map.hdr.pkt_size = sizeof(cmd);
	cmd.map.hdr.opcode = AVCS_CMD_SHARED_MEM_MAP_REGIONS;
	cmd.map.mem_pool_id = 3; /* ADSP_MEMORY_MAP_SHMEM8_4K_POOL */
	cmd.map.num_regions = 1;
	cmd.map.property_flag = 0;
	cmd.region.shm_addr_lsw = lower_32_bits(pa);
	cmd.region.shm_addr_msw = upper_32_bits(pa);
	cmd.region.mem_size_bytes = size;
	core->resp_received = false;
	core->mem_map_handle = 0;
	rc = apr_send_pkt(core->adev, (struct apr_pkt *)&cmd);
	if (rc < 0)
		return rc;
	rc = wait_event_timeout(core->wait, core->resp_received,
				msecs_to_jiffies(1000));
	if (!rc)
		return -ETIMEDOUT;
	*map_handle = core->mem_map_handle;
	pr_info("q6core map mem pa 0x%llx size %u handle 0x%x\n",
		(unsigned long long)pa, size, *map_handle);
	ct_log("core: map handle 0x%x\n", *map_handle);	if (!*map_handle)
		pr_err("q6core map mem failed status 0x%x\n",
			    core->topo_status);
	return *map_handle ? 0 : -EINVAL;
}

static void q6core_unmap_mem_locked(struct q6core *core, uint32_t map_handle)
{
	struct avs_cmd_shared_mem_unmap_regions unmap;

	memset(&unmap, 0, sizeof(unmap));
	unmap.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				  APR_HDR_LEN(APR_HDR_SIZE),
				  APR_PKT_VER);
	unmap.hdr.pkt_size = sizeof(unmap);
	unmap.hdr.opcode = AVCS_CMD_SHARED_MEM_UNMAP_REGIONS;
	unmap.mem_map_handle = map_handle;
	core->resp_received = false;
	apr_send_pkt(core->adev, (struct apr_pkt *)&unmap);
	wait_event_timeout(core->wait, core->resp_received,
			   msecs_to_jiffies(500));
}

/**
 * q6core_register_topologies() - register custom topology blob with the ADSP
 * CORE service. mode 0 = raw-pa (handle 0), 1 = in-band, 2 = CORE mem map.
 */
int q6core_register_topologies(phys_addr_t pa, const void *payload,
			uint32_t size, int mode)
{
	struct q6core *core = g_core;
	struct avcs_cmd_deregister_topologies dereg;
	struct avcs_cmd_register_topologies reg;
	uint32_t map_handle = 0;
	uint32_t topo_status = 0;
	uint32_t map_size;
	int i;
	int rc;

	if (!core)
		return -ENODEV;

	mutex_lock(&core->lock);

	/* deregister all custom topologies first, ignore result */
	memset(&dereg, 0, sizeof(dereg));
	dereg.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				    APR_HDR_LEN(APR_HDR_SIZE),
				    APR_PKT_VER);
	dereg.hdr.pkt_size = sizeof(dereg);
	dereg.hdr.opcode = AVCS_CMD_DEREGISTER_TOPOLOGIES;
	dereg.mode = AVCS_MODE_DEREGISTER_ALL_CUSTOM_TOPOLOGIES;
	core->resp_received = false;
	core->topo_status = 0;
	rc = apr_send_pkt(core->adev, (struct apr_pkt *)&dereg);
	if (rc < 0) {
		mutex_unlock(&core->lock);
		return rc;
	}
	wait_event_timeout(core->wait, core->resp_received,
			   msecs_to_jiffies(500));
	pr_info("q6core dereg all custom topo status 0x%x\n", core->topo_status);
	ct_log("core: dereg status 0x%x\n", core->topo_status);
	memset(&reg, 0, sizeof(reg));
	reg.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				  APR_HDR_LEN(APR_HDR_SIZE),
				  APR_PKT_VER);
	reg.hdr.opcode = AVCS_CMD_REGISTER_TOPOLOGIES;
	reg.payload_size = size;

	if (mode == 2) {
		/* mem-mapped via CORE service map */
		map_size = (size + 4095) & ~4095U;
		rc = q6core_map_mem_locked(core, pa, map_size, &map_handle);
		if (rc) {
			mutex_unlock(&core->lock);
			return rc;
		}
		reg.hdr.pkt_size = sizeof(reg);
		reg.payload_addr_lsw = lower_32_bits(pa);
		reg.payload_addr_msw = upper_32_bits(pa);
		reg.mem_map_handle = map_handle;
		core->resp_received = false;
		core->topo_status = 0;
		rc = apr_send_pkt(core->adev, (struct apr_pkt *)&reg);
		ct_log("core: register sent\n");		if (rc >= 0)
			rc = wait_event_timeout(core->wait, core->resp_received,
						msecs_to_jiffies(10000));
		if (rc < 0) {
			mutex_unlock(&core->lock);
			return rc;
		}
		if (!rc) {
			pr_err("q6core register topologies timeout, leaving handle 0x%x mapped\n",
				map_handle);
		ct_log("core: register TIMEOUT handle 0x%x\n", map_handle);			mutex_unlock(&core->lock);
			return -ETIMEDOUT;
		}
		topo_status = core->topo_status;
		ct_log("core: register status 0x%x\n", topo_status);
		q6core_unmap_mem_locked(core, map_handle);
		ct_log("core: unmap done\n");
		pr_info("q6core register topologies memmap handle 0x%x pa 0x%llx size %u status 0x%x\n",
			map_handle, (unsigned long long)pa, size, topo_status);
		mutex_unlock(&core->lock);
		return topo_status ? -EINVAL : 0;
	}

	if (mode == 1 && payload) {
		/* in-band: addr=0, handle=0, payload appended */
		void *pb;
		uint32_t pkt_size = sizeof(reg) + size;

		reg.hdr.pkt_size = pkt_size;
		pb = kzalloc(pkt_size, GFP_KERNEL);
		if (!pb) {
			mutex_unlock(&core->lock);
			return -ENOMEM;
		}
		memcpy(pb, &reg, sizeof(reg));
		memcpy(pb + sizeof(reg), payload, size);
		struct { struct rpmsg_endpoint *ch; } *pr = dev_get_drvdata(core->adev->dev.parent);

		reg.hdr.src_domain = APR_DOMAIN_APPS;
		reg.hdr.src_svc = core->adev->svc.id;
		reg.hdr.dest_domain = core->adev->domain_id;
		reg.hdr.dest_svc = core->adev->svc.id;
		core->resp_received = false;
		core->topo_status = 0;
		rc = rpmsg_send(pr->ch, pb, pkt_size);
		if (rc == 0)
			pr_info("q6core register inband blocking send ok size %u\n", pkt_size);
		kfree(pb);
	} else {
		/* raw-pa: addr=pa, handle=0, no map */
		reg.hdr.pkt_size = sizeof(reg);
		reg.payload_addr_lsw = lower_32_bits(pa);
		reg.payload_addr_msw = upper_32_bits(pa);
		reg.mem_map_handle = 0;
		core->resp_received = false;
		core->topo_status = 0;
		rc = apr_send_pkt(core->adev, (struct apr_pkt *)&reg);
	}
	if (rc < 0) {
		mutex_unlock(&core->lock);
		return rc;
	}
	rc = wait_event_timeout(core->wait, core->resp_received,
				msecs_to_jiffies(1000));
	if (!rc) {
		pr_err("q6core register topologies timeout\n");
		mutex_unlock(&core->lock);
		return -ETIMEDOUT;
	}
	pr_info("q6core register topologies pa 0x%llx size %u mode %d status 0x%x\n",
		(unsigned long long)pa, size, mode, core->topo_status);
	mutex_unlock(&core->lock);
	if (core->topo_status)
		return -EINVAL;
	return 0;
}
EXPORT_SYMBOL_GPL(q6core_register_topologies);

static int q6core_probe(struct apr_device *adev)
{
	g_core = kzalloc_obj(*g_core);
	if (!g_core)
		return -ENOMEM;

	dev_set_drvdata(&adev->dev, g_core);

	mutex_init(&g_core->lock);
	g_core->adev = adev;
	init_waitqueue_head(&g_core->wait);
	return 0;
}

static void q6core_exit(struct apr_device *adev)
{
	struct q6core *core = dev_get_drvdata(&adev->dev);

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
