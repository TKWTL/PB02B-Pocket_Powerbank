# PB02B Pocket PowerBank · Firmware

TKWTL-PB02B 移动电源固件。以 AT32F423KCU7 为主控，采用 FreeRTOS 和 LVGL，面向 2S 锂电池、SW6306 双向充放电及 160×40 彩色显示系统。

## 硬件与功能

| 器件 | 固件职责 |
| --- | --- |
| AT32F423KCU7 | 系统调度、外设通信、按键、低功耗与界面控制 |
| SW6306 | C1 双向充放电、A1 输出、快充协议、功率限制、能量计量及故障监测 |
| GC9D01 | 160×40 LCD，RGB565 局部刷新、SPI/DMA 传输、背光调节 |
| SC7A20 | 三轴加速度、屏幕自动翻转、水平仪、重力校准、可选运动/抬起唤醒 |
| SD3078 / MS621FE | 实时时钟、后备电池充电管理及备份 RAM 数据保存 |
| WLED | 照明、亮度调节、SOS 闪灯及温控；SW6306 A2 仅作内部计量通路 |

主要功能：

- 主界面显示电池、端口、功率、电压、电流和时钟等信息。
- 中英文多级菜单，支持主题、背光、休眠、端口角色、快充协议和功率设置。
- 软件空载关闭、低电流/慢充模式、SW6306 手动复位及端口新连接时返回主界面。
- 电池容量学习、健康度（SOH）、等效循环次数（EFC）及故障/事件提示。
- 自动休眠、按键与外设唤醒、深睡后恢复菜单现场、低压保护及运输模式。
- 水平仪、SOS、屏幕测试、加速度校准和小恐龙游戏。

## 目录结构

```text
firmware/
├── Applications/
│   ├── *.c              # FreeRTOS 任务入口
│   ├── algorithm/       # 业务算法、配置、命令及器件状态机
│   ├── framework/       # 电源管理、NVM、看门狗及系统接口
│   ├── functions/       # 主界面、工具、游戏及其图像资源
│   ├── menu/            # 菜单状态机、页面树、翻译、渲染及主题
│   ├── fonts/           # Fusion Pixel 中文点阵字体子集
│   └── LVGL/            # LVGL 源码、配置与显示/输入移植
├── Bootstrap/
│   ├── inc/             # 板级接口
│   └── src/             # I2C、SPI、定时器、串口、轻量格式化
├── Drivers/             # SW6306、GC9D01、SC7A20、SD3078、按键、WLED
├── libraries/           # ARM CMSIS 与 AT32F423 外设固件库
├── middlewares/
│   └── freertos/        # FreeRTOS 内核及平台移植
├── project/
│   ├── inc/             # FreeRTOSConfig.h 与平台配置
│   ├── src/             # main、任务创建、时钟与中断入口
│   └── MDK_V5/          # Keil 工程、启动文件及链接脚本
└── Pocket_PowerBank.ATWP # AT32 WorkBench 工程
```

## 软件架构

任务层负责调度，算法层负责业务策略，驱动层负责硬件寄存器和数据镜像，Bootstrap 提供基础外设访问。电源管理和持久化由 framework 统一协调。

UI 读取 RAM 镜像并提交命令，不直接执行 SW6306 等慢速 I2C 事务。LVGL 由 UI 任务统一驱动，器件配置由对应任务串行执行。

| 任务 | 职责 |
| --- | --- |
| `ui_task` | LVGL 刷新、菜单导航、应用生命周期、通知与屏幕方向 |
| `powerdown_task` | 空闲倒计时、休眠策略、设备挂起/恢复与运输模式 |
| `button_task` | 按键消抖与扫描、WLED PWM/SOS 及 A2 命令请求 |
| `sw6306_task` | 周期寄存器刷新、配置请求、重初始化和电源状态维护 |
| `load_task` | SD3078、后备电池策略、NVM 提交及 MCU ADC 按需采样 |
| `sensor_task` | SC7A20 初始化、姿态与温度采样、水平仪数据 |
| `watchdog_task` | 任务运行监督及看门狗服务 |

七个应用任务在 `project/src/freertos_app.c` 静态创建。FreeRTOS 节拍为 1000 Hz；LVGL 使用单 UI 任务、软件绘制及独立内存管理。

### 低功耗与数据保持

- 默认无操作休眠时间为 30s。PM 控制器统一管理 RUN、UI_OFF、SLEEP_PREPARE、DeepSleep 和 Standby 等状态。
- 进入深睡前关闭普通总线访问、排空事务并挂起外设；唤醒时先恢复 MCU 时钟与总线，再恢复设备和界面。
- 实际端口活动、照明及其他业务通过休眠禁止位保持系统运行。
- DeepSleep 保留 RAM；运输模式 Standby 走重新启动路径。菜单运行时设置不等同于 SD3078 备份 RAM 中的出厂容量、循环次数和校准数据。

## 编译与维护

1. 使用 AT32 WorkBench 工程维护平台配置；日常编译打开 [Keil 工程](project/MDK_V5/PB02B-Pocket_PowerBank.uvprojx)，选择 `Pocket_PowerBank` 目标。
2. 工程使用 Arm Compiler 6（armclang）；确认 AT32F423 器件支持包、工程包含路径及链接脚本。
3. 新增 C 文件需同步加入 Keil 工程。菜单与翻译维护在 `menu_pages.c`；新增中文字形按字体文档重新生成。
4. 通过 Keil 构建并使用支持 AT32F423 的调试器下载。检查 MAP 中的 Flash、RAM、任务栈及 NOINIT 区域；涉及寄存器、休眠或显示时序的变更需上板验证。

## 进一步阅读

- [软件架构设计笔记](Applications/ARCHITECTURE.md)（部分为早期设计，当前实现以源码为准）
- [电源管理框架](Applications/framework/pm_framework_readme.md)
- [菜单框架](Applications/menu/menu_readme.md)
- [SW6306 驱动](Drivers/SW6306/readme_SW6306.md)
- [中文字库生成](Applications/fonts/README.md)
- [调度与低功耗回归测试](../debugging/scheduling-regression.md)
- [第三方组件及授权说明](THIRD_PARTY_NOTES.md)

本项目自有代码遵循仓库根目录的 [MIT License](../LICENSE)。第三方代码、字体和素材保留各自的授权条款。
