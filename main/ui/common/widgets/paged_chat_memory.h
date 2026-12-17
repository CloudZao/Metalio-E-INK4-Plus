#pragma once

#include <algorithm>
#include "business/conversation/chat_memory.h"

inline size_t& PagedChatHistoryUsedBytes() {
    static size_t bytes = 0;
    return bytes;
}

inline size_t PagedChatHistoryLimitBytes() {
    return std::min<size_t>(256 * 1024, heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 32);
}

inline size_t PagedChatHistoryReserveBytes() {
    return std::max<size_t>(2 * 1024 * 1024, heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 4);
}

// 仅由 LVGL 线程使用；统计分配块实际大小，包括容器容量和对齐空间。
template <class T>
struct PagedChatHistoryAllocator : ChatAllocator<T> {
    using value_type = T;
    PagedChatHistoryAllocator() noexcept = default;

    template <class U>
    PagedChatHistoryAllocator(const PagedChatHistoryAllocator<U>&) noexcept {}

    T* allocate(size_t n) {
        const size_t limit = PagedChatHistoryLimitBytes();
        const size_t available = PagedChatHistoryUsedBytes() < limit ? limit - PagedChatHistoryUsedBytes() : 0;
        if (n > available / sizeof(T)) {
            throw std::bad_alloc();
        }
        const size_t reserve = PagedChatHistoryReserveBytes();
        FirmwareMemoryDemand demand(n * sizeof(T) + reserve - kFirmwarePsramReserveBytes);
        const size_t free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (free < reserve || n > (free - reserve) / sizeof(T)) {
            throw std::bad_alloc();
        }
        T* p = ChatAllocator<T>::allocate(n);
        const size_t actual = heap_caps_get_allocated_size(p);
        if (actual > available || heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < reserve) {
            ChatAllocator<T>::deallocate(p, n);
            throw std::bad_alloc();
        }
        PagedChatHistoryUsedBytes() += actual;
        return p;
    }

    void deallocate(T* p, size_t n) noexcept {
        PagedChatHistoryUsedBytes() -= heap_caps_get_allocated_size(p);
        ChatAllocator<T>::deallocate(p, n);
    }
};

template <class T, class U>
constexpr bool operator==(PagedChatHistoryAllocator<T>, PagedChatHistoryAllocator<U>) {
    return true;
}

template <class T, class U>
constexpr bool operator!=(PagedChatHistoryAllocator<T>, PagedChatHistoryAllocator<U>) {
    return false;
}

using PagedChatHistoryString = std::basic_string<char, std::char_traits<char>, PagedChatHistoryAllocator<char>>;
template <class T>
using PagedChatHistoryVector = std::vector<T, PagedChatHistoryAllocator<T>>;
