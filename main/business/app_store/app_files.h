#pragma once
#include <cstdio>
#include <memory>
#include <string>
#include "app_api.h"

struct AppFiles;
struct AppStoreItem;
class SdAccessTransaction;

/** @brief 创建托管文件会话，默认访问本应用安装目录 */
std::shared_ptr<AppFiles> AppFilesCreate(const AppStoreItem& item);

/** @brief 取消后台文件操作，closed 为真时永久关闭会话 */
void AppFilesStop(const std::shared_ptr<AppFiles>& state, bool closed);

/** @brief 复制配置并启动后台文件操作，返回成功仅表示接纳 */
int AppFilesStart(const std::shared_ptr<AppFiles>& state, const xz_app_file_config_t* config, uint32_t* id);

/** @brief 复制当前文件任务状态 */
int AppFilesStatus(const std::shared_ptr<AppFiles>& state, uint32_t id, xz_app_file_status_t* result);

/** @brief 复制已完成读取的字节，空缓冲返回所需容量 */
int AppFilesData(const std::shared_ptr<AppFiles>& state, uint32_t id, void* buffer, uint32_t capacity);

/** @brief 复制已完成的属性或目录结果项 */
int AppFilesEntry(const std::shared_ptr<AppFiles>& state, uint32_t id, uint32_t index, xz_app_file_entry_t* result);

/** @brief 将应用或书库路径转换为产品 SD 根相对路径，不执行文件 I/O */
int AppFilesSdPath(const std::shared_ptr<AppFiles>& state, const char* path, char* buffer, uint32_t capacity);

/** @brief 取消并撤销文件任务句柄 */
int AppFilesClose(const std::shared_ptr<AppFiles>& state, uint32_t id);

/** @brief 查询包含已离页任务的全局后台文件工作 */
bool AppFilesBusy();

class AppFileDownload {
public:
    /** @brief 预留本应用文件写入，复制并校验应用或书库路径，不执行 SD 操作 */
    static int Create(const std::shared_ptr<AppFiles>& state, const char* path, bool overwrite,
                      std::shared_ptr<AppFileDownload>& result);

    ~AppFileDownload();

    /** @brief 在网络任务中创建临时文件并取得 SD 事务；父目录必须存在 */
    int Open();

    /** @brief 顺序写入一块数据，失败时保留底层 errno */
    int Write(const void* data, size_t size);

    /** @brief 刷盘关闭并事务替换目标，失败保留旧文件 */
    int Finish();

    /** @brief 在网络工作线程关闭文件、清理临时文件并归还 SD 事务，可重复调用 */
    void Close();

private:
    std::shared_ptr<AppFiles> owner_; // 预留的串行文件写入会话
    std::string target_; // 宿主校验后的目标，不输出日志
    std::string temporary_; // 目标同目录下的宿主临时文件
    std::unique_ptr<SdAccessTransaction> transaction_; // 覆盖关闭、提交及清理
    FILE* file_ = nullptr; // 仅网络工作线程访问
    bool books_ = false; // 成功提交后使书架缓存失效
    bool overwrite_ = false; // 是否允许替换已有目标
};
