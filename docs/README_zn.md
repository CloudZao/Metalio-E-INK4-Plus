# 文档索引

**中文** | [English](README.md)

产品能力与快速开始见[根 README](../README_zn.md)，命令和工具入口见[工具索引](../tools/README_zn.md)。本页按任务组织专题，不复制正文。

## 使用与功能

- [设备使用](device-guide_zn.md)
- [SD 目录与数据保护](sd-storage_zn.md)
- [应用商店](app-store.md)
- [按键与手势](key-bindings_zn.md)
- [Wi-Fi 配置](wifi-config.md)
- [书架搜索与词库](book-search_zn.md)
- [听书与音色试听](audiobook-playback-controls.md)
- [系统字体与扩展字库](ui-font-extension_zn.md)
- [BLE 翻页器](ble-pager_zn.md)
- [WorkBuddy](../main/business/workbuddy/README.md)

## 开发与接口

- [多板型、模块边界与硬件接入](hardware-adaptation_zn.md)
- [ELF 应用、加载器与开发](../tools/elf_app/README_zn.md)
- [UI 调度与阅读任务](ui-scheduling_zn.md)
- [显示与刷新](../main/ui/README_zn.md)
- [Flash 分区](../partitions/README_zn.md)
- [本地文件传输](ap-file-transfer.md)
- [蓝牙音频协议](ble_chip-audio-protocol.md)
- [电量与充电](battery-soc-and-charge.md)
- [低功耗策略](../main/sysmgmt/power/policy/README.md)
- [板级低功耗与音频初始化](metalio-e-ink4-plus.md)
- [WorkBuddy 音频与任务生命周期](../main/business/workbuddy/README.md#音频任务与待机)
- [A2UI 渲染](../main/ui/common/drawing/a2ui/README.md)
- [JPEG 图像实现](../main/infra/image/jpeg/README_zn.md)
- [网点模拟灰色](epd-bayer-dither-gray.md)

## 诊断与测试资料

- [SPV 时序诊断](epd-spv-investigation.md)
- [录音回放诊断](audio-self-test-diagnostics.md)
- [硬件测试矩阵与历史记录](hardware-test-matrix_zn.md)
- [主机回归测试](../tools/tests/README_zn.md)
- [依赖检查](../tools/checks/README_zn.md)
- [VCOM 产测](../tools/vcom/README_zn.md)
- [触控固件](../main/boards/common/input/touch/ft6336u/firmware/README.md)

## 设计方案

- [SD 资源升级方案（未实现）](sd-font-resources-upgrade.md)

## 文档维护

根 README 只介绍产品与主入口；专题维护功能域；工具及模块维护自己的使用和接口；具体 ELF 应用维护各自操作、业务与示例。相同主题只维护一处完整说明，其他位置摘要引用。修改时同步检查语言版本、入链、相对路径和锚点；设计方案和历史测试资料不作为当前能力或验证保证。
