/*
 * Copyright (c) 2021 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FRAMEWORKS_SURFACE_INCLUDE_BUFFER_LOG_H
#define FRAMEWORKS_SURFACE_INCLUDE_BUFFER_LOG_H

#include <hilog/log.h>

#include <atomic>
#include <chrono>
#include <cstdint>

namespace OHOS {
namespace {
// The "0xD001401" is the domain ID for graphic module that alloted by the OS.
#undef LOG_DOMAIN
#define LOG_DOMAIN 0xD001401
#undef LOG_TAG
#define LOG_TAG "Bufferqueue"
}

#if (defined(__aarch64__) || defined(__x86_64__))
#define BPUBI64  "%{public}ld"
#define BPUB_SIZE "%{public}lu"
#define BPUBU64  "%{public}lu"
#else
#define BPUBI64  "%{public}lld"
#define BPUB_SIZE "%{public}u"
#define BPUBU64  "%{public}llu"
#endif

#define B_CPRINTF(func, fmt, ...) \
    func(LOG_CORE, "<%{public}s:%{public}d-%{public}s>: " fmt, \
        __FILE_NAME__, __LINE__, __func__, ##__VA_ARGS__)

#define BLOGD(fmt, ...) B_CPRINTF(HILOG_DEBUG, fmt, ##__VA_ARGS__)
#define BLOGI(fmt, ...) B_CPRINTF(HILOG_INFO, fmt, ##__VA_ARGS__)
#define BLOGW(fmt, ...) B_CPRINTF(HILOG_WARN, fmt, ##__VA_ARGS__)
#define BLOGE(fmt, ...) B_CPRINTF(HILOG_ERROR, fmt, ##__VA_ARGS__)

// High-frequency logs: omit file name, line number and function name to reduce log volume.
#define B_CPRINTF_NOLOC(func, fmt, ...) \
    func(LOG_CORE, fmt, ##__VA_ARGS__)

#define BLOGD_NOLOC(fmt, ...) B_CPRINTF_NOLOC(HILOG_DEBUG, fmt, ##__VA_ARGS__)
#define BLOGI_NOLOC(fmt, ...) B_CPRINTF_NOLOC(HILOG_INFO, fmt, ##__VA_ARGS__)
#define BLOGW_NOLOC(fmt, ...) B_CPRINTF_NOLOC(HILOG_WARN, fmt, ##__VA_ARGS__)
#define BLOGE_NOLOC(fmt, ...) B_CPRINTF_NOLOC(HILOG_ERROR, fmt, ##__VA_ARGS__)

#define BLOGN_FAILURE_RET(ret)                                                         \
    do {                                                                               \
        BLOGE("Fail ret: %{public}d, uniqueId: %{public}" PRIu64 ".", ret, uniqueId_); \
        return ret;                                                                    \
    } while (0)

#define BLOGN_FAILURE_RET_NOLOC(ret)                                                   \
    do {                                                                               \
        BLOGE_NOLOC("<%{public}s>: Fail ret: %{public}d, connectedPid_: %{public}u,"   \
            "uniqueId: %{public}" PRIu64 ".",                                          \
            __func__, ret, connectedPid_, uniqueId_);                                  \
        return ret;                                                                    \
    } while (0)

#define BLOGE_CHECK_AND_RETURN_RET(cond, ret, fmt, ...)  \
    do {                                                 \
        if (!(cond)) {                                   \
            BLOGE(fmt, ##__VA_ARGS__);                   \
            return ret;                                  \
        }                                                \
    } while (0)
} // namespace OHOS

// Two-level expansion so __LINE__ is expanded to the call-site line number before pasting.
#define BLOG_CONCAT_IMPL(a, b) a##b
#define BLOG_CONCAT(a, b) BLOG_CONCAT_IMPL(a, b)

#define BLOGW_LIMIT(format, ...)                                                                \
    do {                                                                                        \
        static constexpr uint64_t LOG_PRINT_INTERVAL_IN_SECOND = 5;                             \
        static std::atomic<bool> BLOG_CONCAT(isFirst, __LINE__) = true;                         \
        static std::atomic<uint64_t> BLOG_CONCAT(preTime, __LINE__) = static_cast<uint64_t>(    \
            std::chrono::duration_cast<std::chrono::seconds>(                                   \
                std::chrono::steady_clock::now().time_since_epoch()).count());                  \
        uint64_t currTime = static_cast<uint64_t>(                                              \
            std::chrono::duration_cast<std::chrono::seconds>(                                   \
                std::chrono::steady_clock::now().time_since_epoch()).count());                  \
        if ((currTime - BLOG_CONCAT(preTime, __LINE__) >= LOG_PRINT_INTERVAL_IN_SECOND) ||      \
            BLOG_CONCAT(isFirst, __LINE__)) {                                                   \
            BLOG_CONCAT(preTime, __LINE__) = currTime;                                          \
            BLOG_CONCAT(isFirst, __LINE__) = false;                                             \
            BLOGW_NOLOC(format, ##__VA_ARGS__);                                                 \
        }                                                                                       \
    } while (0)

#endif // FRAMEWORKS_SURFACE_INCLUDE_BUFFER_LOG_H
