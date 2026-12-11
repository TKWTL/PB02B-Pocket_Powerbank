# Third-party notes · 第三方组件及授权说明

本文记录 PB02B 固件使用的第三方软件、字体、素材及技术参考。版本以仓库内的源码和构建配置为准，未记录的上游修订不作推定。

仓库根目录的 [MIT License](../LICENSE) 适用于本项目自有代码，不替代以下第三方授权。

## 1. 核心库与平台支持

| 组件 | 版本 / 版权 | 授权 | 用途与源码位置 |
| --- | --- | --- | --- |
| [FreeRTOS Kernel](https://github.com/FreeRTOS/FreeRTOS-Kernel) | V10.4.3；Copyright (C) 2020 Amazon.com, Inc. or its affiliates | MIT | 任务调度、队列、同步及 Cortex-M 移植；[middlewares/freertos/source/](middlewares/freertos/source/) |
| [LVGL](https://github.com/lvgl/lvgl/tree/v9.4.0) | V9.4.0；Copyright (c) 2025 LVGL Kft | MIT | GUI、图像、文本、动画、局部绘制；[Applications/LVGL/](Applications/LVGL/) |
| [Arm CMSIS](https://github.com/ARM-software/CMSIS_5) | Core(M) 5.6（本地版本宏）；Arm Limited | Apache-2.0 | Cortex-M4 核心寄存器与编译器适配；[libraries/cmsis/cm4/core_support/](libraries/cmsis/cm4/core_support/) |
| [Artery AT32F423 BSP](https://www.arterytek.com/) | Artery Technology；具体包版本未记录 | 厂商源码头部的版权与免责声明 | 外设驱动、器件头文件、启动和 WorkBench 生成代码；[libraries/drivers/](libraries/drivers/)、[device_support/](libraries/cmsis/cm4/device_support/)、[project/](project/) |

FreeRTOS 的 MIT 授权正文保留在 [FreeRTOS.h](middlewares/freertos/source/include/FreeRTOS.h) 和其他内核源文件中。CMSIS 的版权及 Apache-2.0 声明见 [cmsis_version.h](libraries/cmsis/cm4/core_support/cmsis_version.h)，完整条款见 [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)。雅特力 BSP 的使用与再分发受其面向 Artery MCU 开发的许可条件约束，参见 [at32f423_crm.c](libraries/drivers/src/at32f423_crm.c) 文件头。

LVGL 为本地移植版本；修改包括显示/输入适配、RGB565 局部刷新和 A1 图像处理等。以仓库代码为准，不等同于未经修改的上游发布包。

## 2. 字体

| 字体 | 上游 / 作者 | 授权 | 本地用途及转换 |
| --- | --- | --- | --- |
| Fusion Pixel Font 12px Proportional zh-Hans | [TakWolf/fusion-pixel-font](https://github.com/TakWolf/fusion-pixel-font)；Copyright (c) 2022, TakWolf | SIL OFL 1.1 | [lv_font_menucn_12.c](Applications/fonts/lv_font_menucn_12.c)，按菜单文案提取中文与 ASCII，1bpp，保留原始像素，调整基线 |
| Terminus Font（ter-u14b） | [Terminus Font](https://terminus-font.sourceforge.net/)；Dimitar Toshkov Zhekov | SIL OFL 1.1（上游声明） | [font-terminus-u14b.c](Applications/LVGL/src/font/font-terminus-u14b.c)，8×14 粗体等宽点阵，ASCII 32–126，1bpp；主界面数字和英文菜单 |
| UNSCII-8 | [Viznut / UNSCII](https://viznut.fi/unscii/) | Public Domain（unscii-8 变体） | [lv_font_unscii_8.c](Applications/LVGL/src/font/lv_font_unscii_8.c)，LVGL 自带 8px、1bpp 字体，配置中启用 |

Fusion Pixel 字体的完整原授权和版权保存在 [LICENSE-OFL](Applications/fonts/LICENSE-OFL)，生成方式见 [字体 README](Applications/fonts/README.md) 与 [build_lvgl_font.py](../tools/fonts/build_lvgl_font.py)。Terminus 的原始 BDF 版本未记录，本地暂未发现其独立版权及 OFL 文件；上游字体许可说明见 [官网 Legal information](https://terminus-font.sourceforge.net/) 和 [OFL 1.1](https://openfontlicense.org/open-font-license-official-text/)；发布前应补齐实际使用版本的版权与授权文件。字体衍生数据不按本项目 MIT 许可重新授权。

LVGL 中其他保留的字体（如 Montserrat、Source Han Sans）不等于当前启用的字体；以 [lv_conf.h](Applications/LVGL/lv_conf.h) 为准，分发其源文件时仍须保留对应上游字体许可。

## 3. 菜单、游戏与素材参考

| 项目 | 授权 / 来源 | 本项目中的使用 |
| --- | --- | --- |
| [MiaoUI](https://github.com/JFeng-Z/MiaoUI) | MIT；Copyright (c) 2025 JFeng-Z | 循环菜单、返回位置记忆、PID 滑动动画及应用模型参考；根菜单图标由其 XBM 素材转换为 A1。见 [menu.h](Applications/menu/menu.h)、[menu_ui.c](Applications/menu/menu_ui.c)、[menu_icons.c](Applications/menu/menu_icons.c) |
| [STM32DinoGame](https://github.com/hjl240/STM32DinoGame) | MIT；Copyright (c) 2022 hjl240 | 小恐龙游戏参考，改用 LVGL 渲染与固定对象池；本地 XBM 素材转换为 A1。见 [dinosaur_game.c](Applications/functions/dinosaur_game.c)、[dinosaur_icon.c](Applications/functions/dinosaur_icon.c) |
| 大飞《摇一摇换一签：SC7A20 运动中断调教记录》 | 技术参考；授权未核实 | SC7A20 运动中断/唤醒方案参考，见 [sc7a20_algo.c](Applications/algorithm/sc7a20_algo.c) 的致谢 |

MiaoUI 和 STM32DinoGame 是设计及资源参考，并非本固件直接链接的完整 u8g2 应用库。当前 GUI 使用 LVGL；未在固件目录发现 u8g2 库源码。小恐龙及菜单图标的进一步素材来源，以原始项目的素材声明为准；上游项目的 MIT 授权不自动证明其中所有素材的授权。

## 4. LVGL 内含的第三方组件

- 内置内存分配器 TLSF：本地声明为 BSD，见 [LICENSE_TLSF.txt](Applications/LVGL/src/stdlib/builtin/LICENSE_TLSF.txt)。
- 内置格式化实现：MIT，Copyright (c) 2014 Marco Paland，见 [LICENSE_SPRINTF.txt](Applications/LVGL/src/stdlib/builtin/LICENSE_SPRINTF.txt)。
- [src/libs/](Applications/LVGL/src/libs/) 随源码保留的图像解码、二维码、条码、压缩、字体解析、矢量绘制等模块具有各自授权文件。当前配置关闭 LodePNG、TJpgDec、GIF、QR Code、Barcode、FreeType、Tiny TTF、ThorVG 和 LZ4 等组件；不应将源码存在视为实际链接。
- 分发源码或固件前，按实际分发范围核对并保留各第三方许可证和版权声明，尤其是未随本地源码保留的上游授权文件；本说明不是完整的逐文件许可证审计。

## 5. 上游 MIT 许可正文

以下为本地原先没有独立许可证文件的 LVGL 及两项 MIT 参考项目的上游许可正文。

### LVGL v9.4.0

来源：[LICENCE.txt](https://github.com/lvgl/lvgl/blob/v9.4.0/LICENCE.txt)。

```text
MIT licence
Copyright (c) 2025 LVGL Kft

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

### MiaoUI

来源：[LICENSE](https://github.com/JFeng-Z/MiaoUI/blob/master/LICENSE)。

```text
MIT License

Copyright (c) 2025 JFeng-Z

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### STM32DinoGame

来源：[LICENSE](https://github.com/hjl240/STM32DinoGame/blob/master/LICENSE)。

```text
MIT License

Copyright (c) 2022 hjl240

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
