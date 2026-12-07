# 打地鼠

**中文** | [English](README.md)

397、470 共用 `whack_mole.c`、图标及资源生成脚本。点击九宫格中出现的地鼠得分，可选择难度并开始、暂停或返回。界面跟随宿主语言，内容区至少 480×720，布局按可用宽高计算；不提供横屏重排。

`build_content.py` 从原始 `icon.pbm` 生成图片资源和原创背景循环音频，输出 `assets.bin`、`mole_assets.h`；图片或音频能力不可用时按源码中的能力检查降级。定时更新由宿主管理，退出后不保留回调。

在仓库根目录配置 Python 和对应 ESP 工具链后执行，编译器同目录须有 `readelf`、`objcopy`：

```powershell
./tools/elf_app/build_app.ps1 -Compiler '<RISC-V 编译器完整路径>' -AppDirectory ./tools/elf_app/whack_mole -Target esp32s31
./tools/elf_app/build_app.ps1 -Compiler '<ESP32-S3 编译器完整路径>' -AppDirectory ./tools/elf_app/whack_mole -Target esp32s3
```

输出分别位于 `build/470/whack_mole.elf`、`build/397/whack_mole.elf`，架构产物不能混用。构建不会自动生成安装清单或发布应用；安装前按[公共说明](../README_zn.md#本地安装清单示例)为当前 ELF 配套清单。设备显示、触摸和音频效果需实测。
