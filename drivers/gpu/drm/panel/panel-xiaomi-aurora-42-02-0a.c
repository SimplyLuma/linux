// SPDX-License-Identifier: GPL-2.0-only
/*
 * DRM panel driver for the Xiaomi 14 Ultra (aurora) CSOT 42-02-0a
 * 1440x3200 command-mode DSC 1.2 AMOLED DSI panel.
 *
 * Init/off DCS sequences, timings, and DSC parameters verified against the
 * live device tree of 24031PN0DC (qcom,mdss_dsi_n1_42_02_0a_dsc_cmd).
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

struct xiaomi_aurora_panel {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data *supplies;
};

static const struct regulator_bulk_data xiaomi_aurora_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
	{ .supply = "vddd" },
	{ .supply = "vci" },
};

static inline struct xiaomi_aurora_panel *to_aurora_panel(struct drm_panel *panel)
{
	return container_of(panel, struct xiaomi_aurora_panel, panel);
}

static void xiaomi_aurora_reset(struct xiaomi_aurora_panel *ctx)
{
	/* Stock qcom,mdss-dsi-reset-sequence = <1 1 0 1 1 10> (active-low GPIO) */
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(10000, 11000);
}

static int xiaomi_aurora_on(struct xiaomi_aurora_panel *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbf, 0x04, 0x08, 0x0e, 0x16, 0x1a, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbf, 0x04, 0x08, 0x0e, 0x16, 0x1a, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb1, 0x1c, 0x36, 0x08, 0x37, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb7, 0x1c, 0x36, 0x08, 0x37, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xe1, 0x01, 0x00, 0x99, 0x23, 0x8a, 0x00, 0x00, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc5, 0x0b, 0x0b, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc1, 0x0f, 0x70);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xde, 0x03, 0x00, 0xf7, 0x00, 0xf7, 0x00, 0xf7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc3, 0x99, 0x04, 0x20, 0x15, 0xff, 0x00, 0x04, 0x20, 0x0e, 0xff, 0x00, 0x06, 0x2f, 0x21, 0x06, 0x37, 0x16, 0x06, 0x2f, 0x21, 0x06, 0x37, 0x16, 0x06, 0x2f, 0x21, 0x06, 0x37, 0x16, 0x06, 0x2f, 0x21, 0x06, 0x37, 0x16, 0x06, 0x2f, 0x21, 0x06, 0x37, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0xaa, 0x55, 0xa5, 0x81);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x6f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf5, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0xaa, 0x55, 0xa5, 0x80);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf4, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf3, 0xdc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf8, 0x19);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf5, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfc, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf6, 0x56, 0x56, 0x56, 0x54, 0x57, 0x50);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0x03, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x86, 0x02, 0x15, 0x00, 0x0a, 0x05, 0x7a, 0x03, 0xd1, 0x10, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x86, 0x02, 0x15, 0x00, 0x0a, 0x05, 0x7a, 0x03, 0xd1, 0x10, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x86, 0x02, 0x15, 0x00, 0x0a, 0x05, 0x7a, 0x03, 0xd1, 0x10, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x86, 0x02, 0x15, 0x00, 0x0a, 0x05, 0x7a, 0x03, 0xd1, 0x10, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2a, 0x00, 0x00, 0x05, 0x9f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0x00, 0x00, 0x0c, 0x7f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0x00, 0x14, 0x00, 0x2c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xdf, 0x00, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb4, 0x0c, 0x40, 0x0c, 0x40, 0x0b, 0xa8, 0x0b, 0xa8, 0x0a, 0x70, 0x0a, 0x70, 0x08, 0x88, 0x08, 0x88, 0x05, 0x8c, 0x05, 0x8c, 0x01, 0xf4, 0x01, 0xf4, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb4, 0x10, 0x50, 0x10, 0x50, 0x0f, 0x8c, 0x0f, 0x8c, 0x0d, 0xe8, 0x0d, 0xe8, 0x0b, 0x60, 0x0b, 0x60, 0x07, 0x64, 0x07, 0x64, 0x02, 0x9c, 0x02, 0x9c, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb4, 0x0c, 0x40, 0x0c, 0x40, 0x0b, 0xa8, 0x0b, 0xa8, 0x0a, 0x70, 0x0a, 0x70, 0x08, 0x88, 0x08, 0x88, 0x05, 0x8c, 0x05, 0x8c, 0x01, 0xf4, 0x01, 0xf4, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c, 0x00, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x8a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb4, 0x10, 0x50, 0x10, 0x50, 0x0f, 0x8c, 0x0f, 0x8c, 0x0d, 0xe8, 0x0d, 0xe8, 0x0b, 0x60, 0x0b, 0x60, 0x07, 0x64, 0x07, 0x64, 0x02, 0x9c, 0x02, 0x9c, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24, 0x00, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb7, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb7, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x01, 0xb0, 0x08, 0x00, 0x08, 0x00, 0x08, 0x00, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x89);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x2b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x3f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0x8b, 0x0f, 0x8b, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x53);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x67);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x00, 0x19, 0x00, 0x28, 0x00, 0x28, 0x00, 0x4c, 0x00, 0x4c, 0x00, 0x84, 0x00, 0x84, 0x00, 0xdc, 0x00, 0xdc, 0x01, 0x46);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x48);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x01, 0x46, 0x01, 0x47, 0x01, 0x47, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x01, 0x5a, 0x03, 0x33, 0x03, 0x33, 0x07, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x70);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x07, 0xff, 0x0b, 0x32, 0x0f, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb0, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc3, 0x86, 0x00, 0x81, 0x00, 0x00, 0x00, 0x80, 0x00, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbe, 0x47, 0xcf, 0x4c, 0x4b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x09);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbe, 0x2d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xba, 0x91, 0x01, 0x01, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbc, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb1, 0x0a, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb8, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52, 0x52);

	return dsi_ctx.accum_err;
}

static int xiaomi_aurora_off(struct xiaomi_aurora_panel *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	ctx->dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2c, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 50);
	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	return dsi_ctx.accum_err;
}

static int xiaomi_aurora_prepare(struct drm_panel *panel)
{
	struct xiaomi_aurora_panel *ctx = to_aurora_panel(panel);
	struct drm_dsc_picture_parameter_set pps;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(xiaomi_aurora_supplies),
				    ctx->supplies);
	if (ret < 0)
		return ret;

	xiaomi_aurora_reset(ctx);

	ret = xiaomi_aurora_on(ctx);
	if (ret < 0)
		goto err;

	drm_dsc_pps_payload_pack(&pps, ctx->dsi->dsc);
	mipi_dsi_picture_parameter_set_multi(&dsi_ctx, &pps);
	mipi_dsi_compression_mode_ext_multi(&dsi_ctx, true,
					    MIPI_DSI_COMPRESSION_DSC, 0);

	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xcc, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x0f);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x00);
	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);

	if (dsi_ctx.accum_err < 0) {
		ret = dsi_ctx.accum_err;
		goto err;
	}

	/* Stock panel expects brightness DCS updates in HS mode. */
	ctx->dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	return 0;

err:
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(xiaomi_aurora_supplies),
			       ctx->supplies);
	return ret;
}

static int xiaomi_aurora_unprepare(struct drm_panel *panel)
{
	struct xiaomi_aurora_panel *ctx = to_aurora_panel(panel);

	xiaomi_aurora_off(ctx);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(xiaomi_aurora_supplies),
			       ctx->supplies);

	return 0;
}

/*
 * Command-mode porches padded to 198 px total (90+18+90) so upstream
 * dsi_adjust_pclk_for_compression() (1440*8/30 = 384 px) yields a 1.359 GHz
 * DSI bit clock matching stock qcom,mdss-dsi-panel-clockrate = 1.36 GHz.
 */
static const struct drm_display_mode xiaomi_aurora_mode_120 = {
	.clock = (1440 + 90 + 18 + 90) * (3200 + 16 + 4 + 24) * 120 / 1000,
	.hdisplay = 1440,
	.hsync_start = 1440 + 90,
	.hsync_end = 1440 + 90 + 18,
	.htotal = 1440 + 90 + 18 + 90,
	.vdisplay = 3200,
	.vsync_start = 3200 + 16,
	.vsync_end = 3200 + 16 + 4,
	.vtotal = 3200 + 16 + 4 + 24,
	.width_mm = 70,
	.height_mm = 156,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int xiaomi_aurora_get_modes(struct drm_panel *panel,
				   struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &xiaomi_aurora_mode_120);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	connector->display_info.width_mm = mode->width_mm;
	connector->display_info.height_mm = mode->height_mm;
	drm_mode_probed_add(connector, mode);

	return 1;
}

static const struct drm_panel_funcs xiaomi_aurora_panel_funcs = {
	.prepare = xiaomi_aurora_prepare,
	.unprepare = xiaomi_aurora_unprepare,
	.get_modes = xiaomi_aurora_get_modes,
};

static int xiaomi_aurora_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness = backlight_get_brightness(bl);

	dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	/* Panel uses big-endian 12-bit DBV (qcom,mdss-dsi-bl-inverted-dbv). */
	return mipi_dsi_dcs_set_display_brightness_large(dsi, brightness);
}

static const struct backlight_ops xiaomi_aurora_bl_ops = {
	.update_status = xiaomi_aurora_bl_update_status,
};

static struct backlight_device *
xiaomi_aurora_create_backlight(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 2048,
		.max_brightness = 4095,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					      &xiaomi_aurora_bl_ops, &props);
}

static int xiaomi_aurora_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct xiaomi_aurora_panel *ctx;
	struct drm_dsc_config *dsc;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct xiaomi_aurora_panel, panel,
				   &xiaomi_aurora_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	dsc = devm_kzalloc(dev, sizeof(*dsc), GFP_KERNEL);
	if (!dsc)
		return -ENOMEM;

	dsc->dsc_version_major = 1;
	dsc->dsc_version_minor = 2;
	dsc->slice_height = 20;
	dsc->slice_width = 720;
	dsc->slice_count = 2;
	dsc->bits_per_component = 10;
	dsc->bits_per_pixel = 8 << 4;
	dsc->block_pred_enable = true;
	dsi->dsc = dsc;

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(xiaomi_aurora_supplies),
					    xiaomi_aurora_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS;
	dsi->dsc_slice_per_pkt = 2;
	ctx->panel.prepare_prev_first = true;

	ctx->panel.backlight = xiaomi_aurora_create_backlight(dsi);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		dev_err(dev, "Failed to attach to DSI host: %d\n", ret);
		drm_panel_remove(&ctx->panel);
		return ret;
	}

	return 0;
}

static void xiaomi_aurora_remove(struct mipi_dsi_device *dsi)
{
	struct xiaomi_aurora_panel *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id xiaomi_aurora_of_match[] = {
	{ .compatible = "xiaomi,aurora-42-02-0a-dsc" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, xiaomi_aurora_of_match);

static struct mipi_dsi_driver xiaomi_aurora_driver = {
	.probe = xiaomi_aurora_probe,
	.remove = xiaomi_aurora_remove,
	.driver = {
		.name = "panel-xiaomi-aurora-42-02-0a",
		.of_match_table = xiaomi_aurora_of_match,
	},
};
module_mipi_dsi_driver(xiaomi_aurora_driver);

MODULE_DESCRIPTION("DRM panel driver for Xiaomi 14 Ultra (aurora) 42-02-0a DSC AMOLED");
MODULE_LICENSE("GPL");
