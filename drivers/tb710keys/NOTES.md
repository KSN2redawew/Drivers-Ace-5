# tb710keys — TB710FU 物理电源/音量键 HID 驱动

Status: **v1.0.0.1 — 本机构建通过，待实机验收。**

## 来源

从 `../upstream-ref/s23-windows-11/drivers/s23keys/` 移植（SM8550 Galaxy S23）。
该驱动在 Windows 上已验证音量键；本板 PMIC 拓扑与 S23 相同，硬件常量逐项重新核对后未改。

## 硬件对照（TB710FU）

| 按键 | PMIC / SID | 外设 | PPID | 寄存器 | 有效位 |
|---|---|---|---|---|---|
| 音量加 | PM8550 / 1 (`pmic@1`) | GPIO6 @ `0x8D00` | `0x18D` | `RT_STS 0x10` | bit0，0=按下（active-low） |
| 音量减 | PMK8550 / 0 (`pmic@0`) | PON resin @ `0x1300` | `0x013` | `RT_STS 0x10` | bit6，1=按下 |
| 电源 | PMK8550 / 0 | PON pwrkey @ `0x1300` | `0x013` | `RT_STS 0x10` | bit7，1=按下 |

依据：`work/rtc-fix/build/linux-7.2.6/arch/arm64/boot/dts/qcom/sm8650-lenovo-tb710fu.dts:94-118,1002-1010,1188`、
`pmk8550.dtsi:22,28-45`、`pm8550.dtsi:35,48-56`、`drivers/input/misc/pm8941-pwrkey.c:31-37`、
`drivers/pinctrl/qcom/pinctrl-spmi-gpio.c:115,1138`、`drivers/spmi/spmi-pmic-arb.c:1516,1632`。

SPMI arbiter：core `0x0C400000` / cnfg `0x0C42D000` / obsrvr `0x0C440000`，EE=0（`sm8650.dtsi:6139-6159`）。
U-Boot 侧 `TbSpmiChWriteByte` / `TbPmk8550SleepClkSetup`（`work/woa-mu/Mu-Silicium/Mu_Basecore/ShellPkg/Application/Shell/Tb710BringUp.h`）
已在实机证明本板 arbiter v7、observer 读与 owner 通道写可用。

## 驱动行为

- 双模枚举：
  - `ACPI\TB710001`（Mu DSDT 的 `PON0` 节点，`_CRS` 提供 GSIV 513 唤醒中断）→ 正常路径，PON IRQ 可唤醒 S0ix。
  - `ROOT\TB710KEYS`（旧固件/手工创建）→ 无中断，退回 10 ms 轮询，仅能在系统清醒时工作。
- Report ID 1：Consumer Control（0xE9 音量加 / 0xEA 音量减）。
- Report ID 2：Generic Desktop System Control（0x81 System Power Down，系统按「电源按钮操作」策略处理）。
- 音量/电源状态读取始终走只读 observer；仅 PON APID（owner=EE0）会写：
  - PMIC QPNPINT `0x1311..0x1316`（edge-both + LATCHED_CLR + EN_SET）
  - arbiter `CHNLS+0x100/0x108+0x1000*apid`（ACC_ENABLE / IRQ_CLEAR）
  - PDC pin 1 `0x0B220114`（level-high + enable）
- 日志：`C:\Users\Public\tb710keys.log`。

## 唤醒中断依据

`sm8650.dtsi` SPMI arbiter `interrupts-extended = <&pdc 1 LEVEL_HIGH>`；`qcom,pdc-ranges` 将 PDC pin 1 映射到 GIC
SPI 480+1=481，ACPI GSIV = 481+32 = **513**。DSDT `PON0._CRS` 声明 `Interrupt(..., Level, ActiveHigh, ExclusiveAndWake) { 513 }`。


## 安装 / 回滚

```powershell
# 安装（管理员）
.\install_keys.ps1
# 回滚
.\install_keys.ps1 -Uninstall
```

安装脚本复用 tb710batt 的流程：设备端自签名（`CN=TB710FU-WOA-TestSign`）+ 生成 `.cat` + 创建 `ROOT\TB710KEYS` + `pnputil`。

## 已知限制

- 轮询线程在 S0ix 中不运行；电源键唤醒需要真实 PON 中断路径（SPMI arbiter IRQ → PDC），见后续 S0ix 阶段。
- 音量长按不连续调节（只在状态变化时发报告）。
- 电源键长按为 PMIC 硬件复位（约 10 s），不是 Windows 的滑动关机。
