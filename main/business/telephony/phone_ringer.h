#pragma once

/**
 * @brief 后台循环播放来电铃声并按振铃节奏振动；已在振铃时不重复启动
 * @note 音频硬件被占用时仅振动；振动不受触摸反馈开关与档位影响。
 * @note 仅在内部 RAM 栈的通话任务调用，以安全读取持久化偏好。
 */
void PhoneRingerStart();

/**
 * @brief 停止铃声和振动并等待播放任务归还硬件；超时返回 false，禁止切换通话选路
 */
bool PhoneRingerStop();
