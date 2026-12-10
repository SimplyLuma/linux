/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Author: Kamel Bouhra <kamel.bouhara@bootlin.com>
 */

#ifndef POWER_ON_REASON_H
#define POWER_ON_REASON_H

#define POWER_ON_REASON_REGULAR "regular power-up"
#define POWER_ON_REASON_RTC "RTC wakeup"
#define POWER_ON_REASON_WATCHDOG "watchdog timeout"
#define POWER_ON_REASON_SOFTWARE "software reset"
#define POWER_ON_REASON_RST_BTN "reset button action"
#define POWER_ON_REASON_CPU_CLK_FAIL "CPU clock failure"
#define POWER_ON_REASON_XTAL_FAIL "crystal oscillator failure"
#define POWER_ON_REASON_BROWN_OUT "brown-out reset"
#define POWER_ON_REASON_UNKNOWN "unknown reason"
#define POWER_ON_REASON_HARD_RESET "hard reset"
#define POWER_ON_REASON_SMPL "sudden momentary power loss"
#define POWER_ON_REASON_DC_CHARGER "DC charger insertion"
#define POWER_ON_REASON_USB_CHARGER "USB charger insertion"
#define POWER_ON_REASON_SECONDARY_PMIC "secondary PMIC"
#define POWER_ON_REASON_CABLE "external power supply"
#define POWER_ON_REASON_PWR_KEY "power key press"

#endif /* POWER_ON_REASON_H */
