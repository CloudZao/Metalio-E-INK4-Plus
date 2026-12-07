#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct PhoneContact {
    std::string name;    // UTF-8 姓名
    std::string number;  // 号码，可含 + * #
};

using PhoneContactList = std::shared_ptr<const std::vector<PhoneContact>>;

enum class PhoneContactAddResult : uint8_t {
    Ok,             // 内存数据已更新或无需变更，需保存时安排后台写回
    InvalidName,    // 姓名为空或过长
    InvalidNumber,  // 号码为空、过长或含非法字符
    Exists,         // 号码已在通讯录中
    Full,           // 已达上限
    NotLoaded,      // SD 卡联系人文件尚未加载，避免覆盖已有文件
    Failed,         // 内存不足，操作未接纳
    NotFound,       // 修改或删除时联系人已不存在
};

/** @brief 后台加载通讯录或重试待保存数据；读取失败时禁止覆盖原文件。 */
void PhoneContactsRequestLoad();

/**
 * @brief 保存联系人，内容变化时更新列表并安排后台写入 SD 卡
 * @param name 联系人姓名
 * @param number 联系人号码
 * @param old_number 空指针表示新增，否则按原号码定位联系人
 * @return 校验或保存请求的结果
 */
PhoneContactAddResult PhoneContactsSave(const std::string& name, const std::string& number,
                                         const std::string* old_number = nullptr);

/** @brief 删除号码为 number 的联系人：立即更新内存列表并在后台写回 SD 卡。 */
PhoneContactAddResult PhoneContactsRemove(const std::string& number);

/** @brief 取出并清除最近一次后台保存失败标记，界面据此提示。 */
bool PhoneContactsTakeSaveFailure();

/** @brief 获取当前联系人快照，按添加先后排列；未加载时返回空列表。 */
PhoneContactList PhoneContactsGet();

/** @brief 快照变化计数，界面据此判断是否需要重建列表。 */
uint32_t PhoneContactsVersion();
