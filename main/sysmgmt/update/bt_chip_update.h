#pragma once

/** @brief 蓝牙芯片 SD 卡升级：检查升级包、确认、执行并重启整机 */
class BtChipUpdate {
public:
    /**
     * @brief 在后台任务检查 SD 卡根目录的蓝牙升级包，合法时弹出确认框
     * @return false 表示已有升级在进行或任务创建失败；true 不代表存在升级包
     */
    static bool RequestFromSd();

    /**
     * @brief 开机入口：SD 卡有升级包时，等待蓝牙模式初始化结束并查询版本后走 RequestFromSd 相同流程
     * @return false 表示无升级包、已有升级在进行或任务创建失败
     */
    static bool RequestOnBoot();

    /** @brief 是否有检查或升级正在进行 */
    static bool IsBusy();

private:
    static bool StartTask(bool boot);
    static void UpdateTask(void* argument);
    static void CheckAndUpgrade(bool manual);
};
