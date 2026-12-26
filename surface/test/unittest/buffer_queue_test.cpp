/*
 * Copyright (c) 2021-2025 Huawei Device Co., Ltd.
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
#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <functional>
#include <map>
#include <surface.h>
#include <sys/mman.h>
#include <thread>
#include <gtest/gtest.h>

#include "buffer_consumer_listener.h"
#include "buffer_extra_data_impl.h"
#include "buffer_producer_listener.h"
#define PRIVATE PUBLIC
#include "buffer_queue.h"
#undef PRIVATE
#include "consumer_surface.h"
#include "delegator_adapter.h"
#include "producer_surface_delegator.h"
#include "remote_object_mock.h"
#include "sync_fence.h"
#include "surface_buffer_impl.h"

using namespace testing;
using namespace testing::ext;

namespace OHOS::Rosen {
namespace {
class DropBufferListener : public IBufferConsumerListener {
public:
    void OnBufferAvailable() override
    {
    }

    void OnDropBuffer() override
    {
        dropBufferCount++;
    }

    int32_t dropBufferCount = 0;
};

class DropBufferListenerClazz : public IBufferConsumerListenerClazz {
public:
    void OnBufferAvailable() override
    {
    }

    void OnDropBuffer() override
    {
        dropBufferCount++;
    }

    int32_t dropBufferCount = 0;
};

class CleanCacheBufferInfoListener : public IBufferConsumerListener {
public:
    explicit CleanCacheBufferInfoListener(bool needBufferInfo) : needBufferInfo_(needBufferInfo) {}

    void OnBufferAvailable() override
    {
    }

    bool IsNeedBufferInfo() override
    {
        return needBufferInfo_;
    }

    void OnCleanCacheForBufferInfoMap(std::vector<CleanCacheBufferInfo>& infos) override
    {
        cleanCacheInfoCallCount_++;
        cleanCacheInfoSize_ = infos.size();
        acquiredInfoCount_ = 0;
        nonAcquiredInfoCount_ = 0;
        seqNums_.clear();
        for (const auto& info : infos) {
            if (info.isAcquired) {
                acquiredInfoCount_++;
            } else {
                nonAcquiredInfoCount_++;
            }
            if (info.buffer != nullptr) {
                seqNums_.push_back(info.buffer->GetSeqNum());
            }
        }
    }

    bool needBufferInfo_ = false;
    int32_t cleanCacheInfoCallCount_ = 0;
    size_t cleanCacheInfoSize_ = 0;
    int32_t acquiredInfoCount_ = 0;
    int32_t nonAcquiredInfoCount_ = 0;
    std::vector<uint32_t> seqNums_;
};

class CleanCacheNoNeedInfoListener : public IBufferConsumerListener {
public:
    void OnBufferAvailable() override
    {
    }

    void OnCleanCacheForBufferInfoMap(std::vector<CleanCacheBufferInfo>& infos) override
    {
        cleanCacheForBufferInfoMapCount++;
        bufferInfos = infos;
    }

    bool IsNeedBufferInfo() override
    {
        return false;
    }

    uint32_t cleanCacheForBufferInfoMapCount = 0;
    std::vector<CleanCacheBufferInfo> bufferInfos;
};

class CleanCacheReentrantListener : public IBufferConsumerListener {
public:
    explicit CleanCacheReentrantListener(BufferQueue *bq) : bq_(bq) {}

    void OnBufferAvailable() override
    {
    }

    bool IsNeedBufferInfo() override
    {
        return true;
    }

    void OnCleanCacheForBufferInfoMap(std::vector<CleanCacheBufferInfo>& infos) override
    {
        cleanCacheInfoCallCount_++;
        cleanCacheInfoSize_ = infos.size();
        if (!reentered_) {
            reentered_ = true;
            uniqueId_ = bq_->GetUniqueId();
            innerCleanCacheRet_ = bq_->CleanCache(false, nullptr);
        }
    }

    BufferQueue *bq_ = nullptr;
    bool reentered_ = false;
    int32_t cleanCacheInfoCallCount_ = 0;
    size_t cleanCacheInfoSize_ = 0;
    uint64_t uniqueId_ = 0;
    GSError innerCleanCacheRet_ = GSERROR_OK;
};

class CleanCacheConcurrentListener : public IBufferConsumerListener {
public:
    void OnBufferAvailable() override
    {
    }

    bool IsNeedBufferInfo() override
    {
        return true;
    }

    void OnCleanCacheForBufferInfoMap(std::vector<CleanCacheBufferInfo>& infos) override
    {
        cleanCacheInfoCallCount_++;
        totalInfoCount_ += infos.size();
    }

    std::atomic<int32_t> cleanCacheInfoCallCount_{0};
    std::atomic<size_t> totalInfoCount_{0};
};

// Mock functions for DelegatorAdapter::funcMap_ override
uintptr_t MockConsumerCreate() { return 0x11; }
bool MockSetConsumerClient(uintptr_t, sptr<IRemoteObject>) { return true; }
void MockSetConsumerSurface(uintptr_t, sptr<Surface>) {}
GSError MockDequeueBuffer(uintptr_t, const BufferRequestConfig&, sptr<BufferExtraData>&,
    struct IBufferProducer::RequestBufferReturnValue&) { return GSERROR_BINDER; }
GSError MockQueueBuffer(uintptr_t, sptr<SurfaceBuffer>&, int32_t) { return GSERROR_BINDER; }
void MockConsumerDestroy(uintptr_t) {}
}

class LayerStateChangedProducerListenerTest : public ProducerListenerStub {
public:
    explicit LayerStateChangedProducerListenerTest(std::vector<LayerStateChange>& results) : results_(results) {}
    ~LayerStateChangedProducerListenerTest() override = default;

    GSError OnBufferReleased() override
    {
        return GSERROR_NOT_SUPPORT;
    }

    GSError OnBufferReleasedWithFence(const sptr<SurfaceBuffer>& buffer, const sptr<SyncFence>& fence) override
    {
        (void)buffer;
        (void)fence;
        return GSERROR_NOT_SUPPORT;
    }

    GSError OnPropertyChange(const SurfaceProperty& property) override
    {
        (void)property;
        return GSERROR_NOT_SUPPORT;
    }

    GSError OnLayerStateChanged(LayerStateChange state) override
    {
        results_.emplace_back(state);
        return GSERROR_OK;
    }

    void ResetReleaseFunc() override {}

private:
    std::vector<LayerStateChange>& results_;
};

class BufferQueueTest : public testing::Test {
public:
    static void SetUpTestCase();
    static void TearDownTestCase();

    static inline BufferRequestConfig requestConfig = {
        .width = 0x100,
        .height = 0x100,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 0,
    };
    static inline BufferFlushConfigWithDamages flushConfig = {
        .damages = {
            {
                .w = 0x100,
                .h = 0x100,
            }
        },
    };
    static inline int64_t timestamp = 0;
    static inline std::vector<Rect> damages = {};
    static inline sptr<BufferQueue> bq = nullptr;
    static inline std::map<int32_t, sptr<SurfaceBuffer>> cache;
    static inline sptr<BufferExtraData> bedata = nullptr;
    static inline sptr<ProducerSurfaceDelegator> surfaceDelegator = nullptr;
    static inline sptr<IConsumerSurface> csurface1 = nullptr;
};

void BufferQueueTest::SetUpTestCase()
{
    bq = new BufferQueue("test");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    bq->RegisterConsumerListener(listener);
    bedata = new OHOS::BufferExtraDataImpl;
    csurface1 = IConsumerSurface::Create();
}

void BufferQueueTest::TearDownTestCase()
{
    bq = nullptr;
    bedata = nullptr;
    csurface1 = nullptr;
    surfaceDelegator = nullptr;
    for (auto it : cache) {
        it.second = nullptr;
    }
    cache.clear();
    sleep(2);
}

/*
* Function: GetUsedSize
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetUsedSize and check ret
 */
HWTEST_F(BufferQueueTest, GetUsedSize001, TestSize.Level0)
{
    uint32_t usedSize = bq->GetUsedSize();
    ASSERT_NE(usedSize, -1);
}

/*
* Function: SetQueueSize and GetQueueSize
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetQueueSize for default
*                  2. call SetQueueSize
*                  3. call SetQueueSize again with abnormal input
*                  4. check ret and call GetQueueSize
 */
HWTEST_F(BufferQueueTest, QueueSize001, TestSize.Level0)
{
    ASSERT_EQ(bq->GetQueueSize(), (uint32_t)SURFACE_DEFAULT_QUEUE_SIZE);

    GSError ret = bq->SetQueueSize(2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE + 1);
    ASSERT_NE(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(bq->GetQueueSize(), 2u);
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(1), GSERROR_OK);
    bqTmp = nullptr;
}

/*
* Function: SetQueueSize and GetQueueSize
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetQueueSize 2 times both with abnormal input
*                  2. call GetQueueSize
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, QueueSize002, TestSize.Level0)
{
    GSError ret = bq->SetQueueSize(-1);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ(bq->GetQueueSize(), 2u);

    ret = bq->SetQueueSize(0);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ(bq->GetQueueSize(), 2u);
}

/*
* Function: delegatorMutex_ lock_guard coverage
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Override funcMap_ to prevent real libdelegator.z.so
                   2. RegisterSurfaceDelegator
                   3. RequestBuffer with delegator non-null
                   4. FlushBuffer with delegator non-null
                   5. UnregisterSurfaceDelegator
*/
HWTEST_F(BufferQueueTest, DelegatorMutexCoverage001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = new BufferQueue("test_delegator");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    localBq->RegisterConsumerListener(listener);
    localBq->SetQueueSize(2);

    // Replace all consumer funcMap_ entries with mock functions
    auto& da = DelegatorAdapter::GetInstance();
    auto saved = da.funcMap_;
    da.funcMap_[FunctionFlags::CONSUMER_CREATE_FUNC] = reinterpret_cast<void*>(MockConsumerCreate);
    da.funcMap_[FunctionFlags::SET_CONSUMER_CLIENT_FUNC] = reinterpret_cast<void*>(MockSetConsumerClient);
    da.funcMap_[FunctionFlags::SET_CONSUMER_SURFACE_FUNC] = reinterpret_cast<void*>(MockSetConsumerSurface);
    da.funcMap_[FunctionFlags::CONSUMER_DEQUEUE_BUFFER_FUNC] = reinterpret_cast<void*>(MockDequeueBuffer);
    da.funcMap_[FunctionFlags::CONSUMER_QUEUE_BUFFER_FUNC] = reinterpret_cast<void*>(MockQueueBuffer);
    da.funcMap_[FunctionFlags::CONSUMER_DESTROY_FUNC] = reinterpret_cast<void*>(MockConsumerDestroy);

    auto ret = localBq->RegisterSurfaceDelegator(new IRemoteObjectMocker(), csurface1);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(localBq->sptrCSurfaceDelegator_, nullptr);

    IBufferProducer::RequestBufferReturnValue retval;
    ret = localBq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_BINDER);

    uint32_t seq = 100;
    localBq->bufferQueueCache_[seq].buffer = new SurfaceBufferImpl(seq);
    localBq->bufferQueueCache_[seq].state = BUFFER_STATE_REQUESTED;
    localBq->bufferQueueCache_[seq].config = { .usage = 0 };

    sptr<SyncFence> fence = SyncFence::INVALID_FENCE;
    ret = localBq->FlushBuffer(seq, bedata, fence, flushConfig);
    ASSERT_TRUE(ret == GSERROR_OK || ret == GSERROR_BINDER);

    ret = localBq->UnregisterSurfaceDelegator();
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(localBq->sptrCSurfaceDelegator_, nullptr);

    da.funcMap_ = saved;
    da.handle_ = nullptr;
}

/*
* Function: RequestBuffer, FlushBuffer, AcquireBuffer and ReleaseBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer and FlushBuffer
*                  2. call AcquireBuffer and ReleaseBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;

    // first request
    ASSERT_EQ(bq->freeList_.size(), 0);
    ASSERT_EQ(bq->dirtyList_.size(), 0);
    ASSERT_EQ(bq->GetUsedSize(), 0);
    ASSERT_EQ(bq->bufferQueueSize_, 2);
    ASSERT_EQ(bq->detachReserveSlotNum_, 0);

    auto start = std::chrono::high_resolution_clock::now();
    auto ret = bq->RequestBuffer(requestConfig, bedata, retval);
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "RequestBuffer costs: " << duration.count() << "ms" << std::endl;

    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);
    ASSERT_GE(retval.sequence, 0);

    // add cache
    cache[retval.sequence] = retval.buffer;

    // buffer queue will map
    uint8_t *addr1 = reinterpret_cast<uint8_t*>(retval.buffer->GetVirAddr());
    ASSERT_NE(addr1, nullptr);
    addr1[0] = 5;

    bq->sptrCSurfaceDelegator_ = nullptr;
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);

    uint8_t *addr2 = reinterpret_cast<uint8_t*>(retval.buffer->GetVirAddr());
    ASSERT_NE(addr2, nullptr);
    if (addr2 != nullptr) {
        ASSERT_EQ(addr2[0], 5u);
    }

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call CancelBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel002, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;

    // not first request
    ASSERT_EQ(bq->freeList_.size(), 1);
    ASSERT_EQ(bq->dirtyList_.size(), 0);
    ASSERT_EQ(bq->GetUsedSize(), 1);
    ASSERT_EQ(bq->bufferQueueSize_, 2);
    ASSERT_EQ(bq->detachReserveSlotNum_, 0);
    auto start = std::chrono::high_resolution_clock::now();
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "RequestBuffer costs: " << duration.count() << "ms" << std::endl;

    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call CancelBuffer 2 times
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel003, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;

    // not first request
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_NE(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer and FlushBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call FlushBuffer 2 times
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel004, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;

    // not first request
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_NE(ret, OHOS::GSERROR_OK);
}

/*
* Function: AcquireBuffer and ReleaseBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call AcquireBuffer
*                  2. call ReleaseBuffer 2 times
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel005, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer;

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    GSError ret = bq->AcquireBuffer(buffer, acquireFence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(buffer->GetSyncFence(), nullptr);
    buffer->SetAndMergeSyncFence(SyncFence::INVALID_FENCE);
    ASSERT_NE(buffer->GetSyncFence(), nullptr);
    ASSERT_FALSE(buffer->GetSyncFence()->IsValid());
    sptr<SyncFence> ReleaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(buffer, ReleaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->ReleaseBuffer(buffer, ReleaseFence);
    ASSERT_NE(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer, and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer and CancelBuffer by different retval
*                  2. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel006, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;
    GSError ret;

    // not alloc
    ret = bq->RequestBuffer(requestConfig, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);
    ASSERT_EQ(retval1.buffer, nullptr);

    // alloc
    ret = bq->RequestBuffer(requestConfig, bedata, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval2.sequence, 0);
    ASSERT_NE(retval2.buffer, nullptr);

    cache[retval2.sequence] = retval2.buffer;

    // no buffer
    ASSERT_EQ(bq->freeList_.size(), 0);
    ASSERT_EQ(bq->dirtyList_.size(), 0);
    ASSERT_EQ(bq->GetUsedSize(), 2u);
    ASSERT_EQ(bq->bufferQueueSize_, 2);
    ASSERT_EQ(bq->detachReserveSlotNum_, 0);
    auto start = std::chrono::high_resolution_clock::now();
    ret = bq->RequestBuffer(requestConfig, bedata, retval3);
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "RequestBuffer costs: " << duration.count() << "ms" << std::endl;

    ASSERT_NE(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(retval3.buffer, nullptr);

    ret = bq->CancelBuffer(retval1.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->CancelBuffer(retval2.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->CancelBuffer(retval3.sequence, bedata);
    ASSERT_NE(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer, ReleaseBuffer and FlushBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call ReleaseBuffer
*                  3. call FlushBuffer
*                  4. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel007, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;

    // not alloc
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);

    retval.buffer = cache[retval.sequence];
    retval.buffer->SetAndMergeSyncFence(new SyncFence(0));
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_NE(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: AcquireBuffer, FlushBuffer and ReleaseBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call AcquireBuffer
*                  2. call FlushBuffer
*                  3. call ReleaseBuffer
*                  4. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel008, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;

    // acq from last test
    GSError ret = bq->AcquireBuffer(buffer, acquireFence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    uint32_t sequence;
    for (auto it = cache.begin(); it != cache.end(); it++) {
        if (it->second.GetRefPtr() == buffer.GetRefPtr()) {
            sequence = it->first;
        }
    }
    ASSERT_GE(sequence, 0);

    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_NE(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call CancelBuffer
*                  3. check retval and ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel009, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig deleteconfig = requestConfig;
    deleteconfig.width = 1921;

    GSError ret = bq->RequestBuffer(deleteconfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(retval.deletingBuffers.size(), 1u);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_NE(retval.buffer, nullptr);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer, FlushBuffer, AcquireBuffer and ReleaseBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer and FlushBuffer
*                  2. call AcquireBuffer and ReleaseBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel0010, Function | MediumTest | Level2)
{
    IBufferProducer::RequestBufferReturnValue retval;
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;

    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);

    ret = bq->RequestBuffer(requestConfig, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);
    ASSERT_NE(retval1.buffer, nullptr);

    ASSERT_EQ(bq->freeList_.size(), 0);
    ASSERT_EQ(bq->GetUsedSize(), 2u);
    ASSERT_EQ(bq->bufferQueueSize_, 2);
    ASSERT_EQ(bq->detachReserveSlotNum_, 0);
    ASSERT_EQ(bq->dirtyList_.size(), 0);

    bq->SetRequestBufferNoblockMode(true);
    bq->SetProducerCanDrop(true);
    bool noblock = false;
    bq->GetRequestBufferNoblockMode(noblock);
    ASSERT_TRUE(noblock);
    auto start = std::chrono::high_resolution_clock::now();
    ret = bq->RequestBuffer(requestConfig, bedata, retval2);
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "RequestBuffer costs: " << duration.count() << "ms" << std::endl;

    ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->CancelBuffer(retval1.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call CancelBuffer
*                  3. check retval and ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel0011, Function | MediumTest | Level2)
{
    IBufferProducer::RequestBufferReturnValue retval;
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    bq->CleanCache(false, nullptr);
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);

    ret = bq->RequestBuffer(requestConfig, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    // no buffer
    ASSERT_EQ(bq->freeList_.size(), 0);
    ASSERT_EQ(bq->GetUsedSize(), 2u);
    ASSERT_EQ(bq->bufferQueueSize_, 2);
    ASSERT_EQ(bq->detachReserveSlotNum_, 0);
    ASSERT_EQ(bq->dirtyList_.size(), 2);

    auto start = std::chrono::high_resolution_clock::now();
    ret = bq->RequestBuffer(requestConfig, bedata, retval2);
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "RequestBuffer costs: " << duration.count() << "ms" << std::endl;

    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->CancelBuffer(retval2.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->AcquireBuffer(retval2.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(retval2.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    bq->SetRequestBufferNoblockMode(false);
    bool noblock = true;
    bq->GetRequestBufferNoblockMode(noblock);
    ASSERT_FALSE(noblock);
}

/*
* Function: RequestBuffer and CancelBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RequestBuffer
*                  2. call CancelBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, ReqCanFluAcqRel0012, Function | MediumTest | Level2)
{
    bq->CleanCache(false, nullptr);
    IBufferProducer::RequestBufferReturnValue retval;

    for (auto i = 0; i != 1000; i++) {
        GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);

        ret = bq->CancelBuffer(retval.sequence, bedata);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);
    }
}

/*
 * Function: GetLastConsumeTime
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call GetLastConsumeTime
 *                  2. check lastConsumeTime
 */
HWTEST_F(BufferQueueTest, GetLastConsumeTimeTest, TestSize.Level0)
{
    int64_t lastConsumeTime = 0;
    bq->GetLastConsumeTime(lastConsumeTime);
    std::cout << "lastConsumeTime = " << lastConsumeTime << std::endl;
    ASSERT_NE(lastConsumeTime, 0);
}

/*
* Function: SetDesiredPresentTimestampAndUiTimestamp
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetDesiredPresentTimestampAndUiTimestamp with different parameter and check ret
*                  2. call SetDesiredPresentTimestampAndUiTimestamp with empty parameter and check ret
*                  3. repeatly call SetDesiredPresentTimestampAndUiTimestamp with different parameter and check ret
 */
HWTEST_F(BufferQueueTest, SetDesiredPresentTimestampAndUiTimestamp001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig config = requestConfig;
    config.width = 1921;
    GSError ret = bq->RequestBuffer(config, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);

    // call SetDesiredPresentTimestampAndUiTimestamp with different uiTimestamp and desireTimestamp, check ret
    int64_t desiredPresentTimestamp = 0;
    uint64_t uiTimestamp = 2;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, false);

    desiredPresentTimestamp = -1;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_GT(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, 0);
    ASSERT_NE(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, true);

    desiredPresentTimestamp = 1;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, desiredPresentTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, false);

    // call SetDesiredPresentTimestampAndUiTimestamp with empty uiTimestamp and desireTimestamp, check ret
    desiredPresentTimestamp = 0;
    uiTimestamp = 0;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_NE(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, desiredPresentTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, true);

    //repeatly call SetDesiredPresentTimestampAndUiTimestamp with different uiTimestamp and desireTimestamp, check ret
    desiredPresentTimestamp = 0;
    uiTimestamp = 2;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, false);

    desiredPresentTimestamp = -1;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_GT(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, 0);
    ASSERT_NE(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, true);

    desiredPresentTimestamp = 1;
    bq->SetDesiredPresentTimestampAndUiTimestamp(retval.sequence, desiredPresentTimestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].desiredPresentTimestamp, desiredPresentTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].timestamp, uiTimestamp);
    ASSERT_EQ(bq->bufferQueueCache_[retval.sequence].isAutoTimestamp, false);

    ret = bq->CancelBuffer(retval.sequence, bedata);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: RequestBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. set BufferRequestConfig with abnormal value
*                  2. call RequestBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, RequestBuffer001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig config = requestConfig;
    config.width = -1;

    GSError ret = bq->RequestBuffer(config, bedata, retval);
    ASSERT_EQ(ret, OHOS::SURFACE_ERROR_UNKOWN);
}

/*
* Function: RequestBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. set BufferRequestConfig with abnormal value
*                  2. call RequestBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, RequestBuffer002, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig config = requestConfig;
    config.height = -1;

    GSError ret = bq->RequestBuffer(config, bedata, retval);
    ASSERT_EQ(ret, OHOS::SURFACE_ERROR_UNKOWN);
}

/*
* Function: RequestBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. set BufferRequestConfig with abnormal value
*                  2. call RequestBuffer
*                  3. check ret
 */
HWTEST_F(BufferQueueTest, RequestBuffer006, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig config = requestConfig;
    config.format = -1;

    GSError ret = bq->RequestBuffer(config, bedata, retval);
    ASSERT_EQ(ret, OHOS::SURFACE_ERROR_UNKOWN);
}

/*
* Function: QueryIfBufferAvailable
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call QueryIfBufferAvailable and check ret
 */
HWTEST_F(BufferQueueTest, QueryIfBufferAvailable001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    bool ret = bq->QueryIfBufferAvailable();
    ASSERT_EQ(ret, true);

    GSError reqRet = OHOS::GSERROR_OK;
    IBufferProducer::RequestBufferReturnValue retval;
    BufferRequestConfig config = requestConfig;
    while (reqRet != OHOS::GSERROR_NO_BUFFER) {
        reqRet = bq->RequestBuffer(config, bedata, retval);
    }

    ret = bq->QueryIfBufferAvailable();
    ASSERT_EQ(ret, false);
}

/*
* Function: GetName
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetName and check ret
 */
HWTEST_F(BufferQueueTest, GetName001, TestSize.Level0)
{
    std::string name("na");
    GSError ret = bq->GetName(name);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(name, "na");
}

/*
* Function: RegisterConsumerListener
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RegisterConsumerListener and check ret
 */
HWTEST_F(BufferQueueTest, RegisterConsumerListener001, TestSize.Level0)
{
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    GSError ret = bq->RegisterConsumerListener(listener);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: SetDefaultWidthAndHeight
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetDefaultWidthAndHeight and check ret
 */
HWTEST_F(BufferQueueTest, SetDefaultWidthAndHeight001, TestSize.Level0)
{
    int width = 0;
    int height = 0;
    GSError ret = bq->SetDefaultWidthAndHeight(width, height);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);

    width = 1;
    ret = bq->SetDefaultWidthAndHeight(width, height);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);

    width = 80;
    height = 80;
    ret = bq->SetDefaultWidthAndHeight(width, height);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: GetDefaultWidth and GetDefaultHeight
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetDefaultWidth and check ret
 */
HWTEST_F(BufferQueueTest, GetDefaultWidth001, TestSize.Level0)
{
    int32_t width = 80;
    int32_t height = 80;
    GSError ret = bq->SetDefaultWidthAndHeight(width, height);
    ASSERT_EQ(ret, GSERROR_OK);

    ASSERT_EQ(width, bq->GetDefaultWidth());
    ASSERT_EQ(height, bq->GetDefaultHeight());
}

/*
* Function: SetDefaultUsage and GetDefaultUsage
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetDefaultUsage and check ret
 */
HWTEST_F(BufferQueueTest, SetDefaultUsage001, TestSize.Level0)
{
    uint64_t usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA;
    GSError ret = bq->SetDefaultUsage(usage);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(usage, bq->GetDefaultUsage());
}

/*
* Function: CleanCache
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call CleanCache and check ret
 */
HWTEST_F(BufferQueueTest, CleanCache001, TestSize.Level0)
{
    GSError ret = bq->CleanCache(false, nullptr);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: AttachBufferUpdateStatus
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call AttachBufferUpdateStatus and check ret
 */
HWTEST_F(BufferQueueTest, AttachBufferUpdateStatus, TestSize.Level0)
{
    uint32_t sequence = 2;
    int32_t timeOut = 6;
    std::mutex mutex_;
    std::unique_lock<std::mutex> lock(mutex_);
    auto mapIter = bq->bufferQueueCache_.find(sequence);
    GSError ret = bq->AttachBufferUpdateStatus(lock, sequence, timeOut, mapIter);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: AttachBufferUpdateStatus
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. a buffer in cache is left in BUFFER_STATE_REQUESTED so the wait branch is exercised
*                  2. while AttachBufferUpdateStatus is blocked in wait_for (lock released),
*                     another thread calls OnConsumerDied -> ClearLocked which clears bufferQueueCache_
*                  3. the waiter must wake via waitAttachCon_ notify, re-find the entry by sequence,
*                     find it gone, and return SURFACE_ERROR_BUFFER_STATE_INVALID instead of
*                     dereferencing the now-invalid mapIter (use-after-free)
*/
HWTEST_F(BufferQueueTest, AttachBufferUpdateStatusClearLockedRace, TestSize.Level0)
{
    sptr<BufferQueue> localBq = new BufferQueue("attachRace");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    localBq->RegisterConsumerListener(listener);
    ASSERT_EQ(localBq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);

    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_EQ(localBq->AllocBuffer(buffer, nullptr, requestConfig, lock), GSERROR_OK);
    }
    uint32_t sequence = buffer->GetSeqNum();
    ASSERT_NE(localBq->bufferQueueCache_.find(sequence), localBq->bufferQueueCache_.end());

    std::atomic<bool> attachStarted { false };
    std::atomic<GSError> attachRet { GSERROR_OK };
    std::thread attachThread([&localBq, &sequence, &attachStarted, &attachRet]() {
        std::unique_lock<std::mutex> lock(localBq->mutex_);
        auto mapIter = localBq->bufferQueueCache_.find(sequence);
        attachStarted.store(true);
        attachRet.store(localBq->AttachBufferUpdateStatus(lock, sequence, 1000, mapIter));
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ASSERT_TRUE(attachStarted.load());

    std::thread clearThread([&localBq]() {
        localBq->OnConsumerDied();
    });
    clearThread.join();
    attachThread.join();

    EXPECT_EQ(attachRet.load(), SURFACE_ERROR_BUFFER_STATE_INVALID);
    EXPECT_EQ(localBq->bufferQueueCache_.find(sequence), localBq->bufferQueueCache_.end());
}

/*
* Function: AttachBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call AttachBuffer, DetachBuffer and check ret
 */
HWTEST_F(BufferQueueTest, AttachBufferAndDetachBuffer001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    int32_t timeOut = 6;
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->AttachBuffer(retval.buffer, timeOut);
    ASSERT_EQ(ret, GSERROR_INVALID_OPERATING);
    EXPECT_EQ(bq->DetachBuffer(retval.buffer), GSERROR_INVALID_ARGUMENTS);
    sptr<SurfaceBuffer> buffer = nullptr;
    EXPECT_EQ(bq->DetachBuffer(buffer), GSERROR_INVALID_ARGUMENTS);
}

/*
* Function: AttachBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. allocate real BufferHandle via AllocBuffer then DetachBuffer to free queue slot
*                  2. call AttachBuffer, DetachBuffer and check ret
*/
HWTEST_F(BufferQueueTest, AttachBufferAndDetachBuffer002, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    int32_t timeOut = 6;
    EXPECT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_EQ(bq->AllocBuffer(buffer, nullptr, requestConfig, lock), GSERROR_OK);
    }
    ASSERT_EQ(bq->DetachBuffer(buffer), GSERROR_OK);
    GSError ret = bq->AttachBuffer(buffer, timeOut);
    sptr<SurfaceBuffer> buffer1 = SurfaceBuffer::Create();
    ASSERT_NE(buffer1, nullptr);
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_EQ(bq->AllocBuffer(buffer1, nullptr, requestConfig, lock), GSERROR_OK);
    }
    ASSERT_EQ(bq->DetachBuffer(buffer1), GSERROR_OK);
    EXPECT_EQ(bq->GetUsedSize(), 1);
    ASSERT_EQ(ret, GSERROR_OK);
    EXPECT_EQ(bq->AttachBuffer(buffer1, timeOut), GSERROR_OK);
    bq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    bq->AttachBuffer(buffer, timeOut);
    ASSERT_EQ(ret, GSERROR_OK);
    ret= bq->DetachBuffer(buffer);
    EXPECT_EQ(ret, GSERROR_NO_ENTRY);
    EXPECT_EQ(bq->DetachBuffer(buffer1), GSERROR_NO_ENTRY);
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_EQ(bq->AllocBuffer(buffer1, nullptr, requestConfig, lock), GSERROR_OK);
    }
    EXPECT_EQ(bq->DetachBuffer(buffer1), GSERROR_OK);
}

/*
* Function: AttachBufferUpdateBufferInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. construct a SurfaceBuffer without BufferHandle so Map() will fail
*                  2. call AttachBufferUpdateBufferInfo with needMap=true
*                  3. check that the return value is not GSERROR_OK (Map error propagated)
*/
HWTEST_F(BufferQueueTest, AttachBufferUpdateBufferInfoMapFail001, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    GSError ret = bq->AttachBufferUpdateBufferInfo(buffer, true);
    EXPECT_NE(ret, GSERROR_OK);
}

/*
* Function: AttachBufferUpdateBufferInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. construct a SurfaceBuffer without BufferHandle
*                  2. call AttachBufferUpdateBufferInfo with needMap=false (skip Map)
*                  3. check that the return value is GSERROR_OK
*/
HWTEST_F(BufferQueueTest, AttachBufferUpdateBufferInfoNoMap001, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    GSError ret = bq->AttachBufferUpdateBufferInfo(buffer, false);
    EXPECT_EQ(ret, GSERROR_OK);
}

/*
* Function: AttachBufferToQueue
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. construct a SurfaceBuffer without BufferHandle so Map() will fail
*                  2. call AttachBufferToQueue with PRODUCER_INVOKER and check ret is not GSERROR_OK
*                  3. check that the buffer is NOT added to bufferQueueCache_ (GetUsedSize unchanged)
*/
HWTEST_F(BufferQueueTest, AttachBufferToQueueMapFailNotInQueue001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    EXPECT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    uint32_t usedSizeBefore = bq->GetUsedSize();
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    GSError ret = bq->AttachBufferToQueue(buffer, InvokerType::PRODUCER_INVOKER);
    EXPECT_NE(ret, GSERROR_OK);
    EXPECT_EQ(bq->GetUsedSize(), usedSizeBefore);
}

/*
* Function: AttachBufferUpdateBufferInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. allocate a real BufferHandle via AllocBuffer then DetachBuffer to free queue slot
*                  2. corrupt surface buffer width/height to verify they get reset afterwards
*                  3. call AttachBufferUpdateBufferInfo with needMap=true (Map succeeds, handle already mapped)
*                  4. check that ret is GSERROR_OK and width/height are synced with GetWidth()/GetHeight()
*/
HWTEST_F(BufferQueueTest, AttachBufferUpdateBufferInfoSuccess001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    EXPECT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_EQ(bq->AllocBuffer(buffer, nullptr, requestConfig, lock), GSERROR_OK);
    }
    ASSERT_EQ(bq->DetachBuffer(buffer), GSERROR_OK);
    buffer->SetSurfaceBufferWidth(0);
    buffer->SetSurfaceBufferHeight(0);
    GSError ret = bq->AttachBufferUpdateBufferInfo(buffer, true);
    EXPECT_EQ(ret, GSERROR_OK);
    EXPECT_EQ(buffer->GetSurfaceBufferWidth(), buffer->GetWidth());
    EXPECT_EQ(buffer->GetSurfaceBufferHeight(), buffer->GetHeight());
    EXPECT_EQ(buffer->GetSurfaceBufferWidth(), requestConfig.width);
    EXPECT_EQ(buffer->GetSurfaceBufferHeight(), requestConfig.height);
}

/*
* Function: AttachBufferUpdateBufferInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. construct a SurfaceBuffer without BufferHandle (GetWidth/Height return -1)
*                  2. call AttachBufferUpdateBufferInfo with needMap=false (skip Map)
*                  3. check ret is GSERROR_OK and width/height are synced to GetWidth()/GetHeight() (=-1)
*/
HWTEST_F(BufferQueueTest, AttachBufferUpdateBufferInfoSetSize001, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    EXPECT_EQ(buffer->GetSurfaceBufferWidth(), 0);
    EXPECT_EQ(buffer->GetSurfaceBufferHeight(), 0);
    GSError ret = bq->AttachBufferUpdateBufferInfo(buffer, false);
    EXPECT_EQ(ret, GSERROR_OK);
    EXPECT_EQ(buffer->GetSurfaceBufferWidth(), buffer->GetWidth());
    EXPECT_EQ(buffer->GetSurfaceBufferHeight(), buffer->GetHeight());
}

/*
* Function: AttachBufferToQueue
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. use a local BufferQueue with detachReserveSlotNum_ preset to 1
*                  2. attach a SurfaceBuffer without BufferHandle (Map fails) as CONSUMER_INVOKER
*                  3. check ret is not GSERROR_OK, buffer not in cache, detachReserveSlotNum_ restored
*/
HWTEST_F(BufferQueueTest, AttachBufferToQueueMapFailRestoreReserveSlot001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("testReserveSlotRestore");
    ASSERT_NE(tmpBq, nullptr);
    EXPECT_EQ(tmpBq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    tmpBq->CleanCache(false, nullptr);
    tmpBq->detachReserveSlotNum_ = 1;
    uint32_t reserveBefore = tmpBq->detachReserveSlotNum_;

    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    ASSERT_NE(buffer, nullptr);
    GSError ret = tmpBq->AttachBufferToQueue(buffer, InvokerType::CONSUMER_INVOKER);
    EXPECT_NE(ret, GSERROR_OK);
    EXPECT_EQ(tmpBq->detachReserveSlotNum_, reserveBefore);
    EXPECT_FALSE(tmpBq->IsCached(buffer->GetSeqNum()));

    tmpBq->detachReserveSlotNum_ = 0;
}

/*
* Function: RegisterDeleteBufferListener
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RegisterDeleteBufferListener and check ret
 */
HWTEST_F(BufferQueueTest, RegisterDeleteBufferListener001, TestSize.Level0)
{
    GSError ret = bq->RegisterDeleteBufferListener(nullptr, true);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: QueueAndDequeueDelegator
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RegisterSurfaceDelegator and check ret
*                  2. call RequestBuffer and check ret (this will call DelegatorDequeueBuffer)
*                  3. call FlushBuffer and check ret (this will call DelegatorQueueBuffer)
 */
HWTEST_F(BufferQueueTest, QueueAndDequeueDelegator001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    auto ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: SetSurfaceSourceType and GetSurfaceSourceType
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetSurfaceSourceType and check ret
*                  2. call GetSurfaceSourceType and check the value
*/
HWTEST_F(BufferQueueTest, SurfaceSourceType001, TestSize.Level0)
{
    OHSurfaceSource sourceType = OHSurfaceSource::OH_SURFACE_SOURCE_VIDEO;
    GSError ret = bq->SetSurfaceSourceType(sourceType);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(sourceType, bq->GetSurfaceSourceType());
}

/*
* Function: SetSurfaceAppFrameworkType
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetSurfaceAppFrameworkType and check ret
*/
HWTEST_F(BufferQueueTest, SetSurfaceAppFrameworkType001, TestSize.Level0)
{
    std::string type = "";
    GSError ret = bq->SetSurfaceAppFrameworkType(type);
    ASSERT_EQ(ret, OHOS::GSERROR_NO_ENTRY);

    std::string type1 = "AAAAABBBBBCCCCCDDDDDEEEEEFFFFFGGGGGAAAAABBBBBCCCCCDDDDDEEEEEFFFFFGGGGG";
    ret = bq->SetSurfaceAppFrameworkType(type1);
    ASSERT_EQ(ret, OHOS::GSERROR_OUT_OF_RANGE);

    std::string type2 = "test";
    ret = bq->SetSurfaceAppFrameworkType(type2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: GetSurfaceAppFrameworkType
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetSurfaceAppFrameworkType and check value
*/
HWTEST_F(BufferQueueTest, GetSurfaceAppFrameworkType001, TestSize.Level0)
{
    std::string type = "test";
    GSError ret = bq->SetSurfaceAppFrameworkType(type);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bq->GetSurfaceAppFrameworkType(), "test");
}

/*
* Function: SetGlobalAlpha and GetGlobalAlpha
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetGlobalAlpha and check value
*                  2. call GetGlobalAlpha and check value
*/
HWTEST_F(BufferQueueTest, SetGlobalAlpha001, TestSize.Level0)
{
    int32_t alpha = 255;
    GSError ret = bq->SetGlobalAlpha(alpha);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    int32_t resultAlpha = -1;
    ret = bq->GetGlobalAlpha(resultAlpha);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(resultAlpha, alpha);
}

/*
* Function: SetFrameGravity and GetGlobalAlpha
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetFrameGravity and check value
*                  2. call GetGlobalAlpha and check value
*/
HWTEST_F(BufferQueueTest, SetFrameGravity001, TestSize.Level0)
{
    int32_t frameGravity = 15;
    GSError ret = bq->SetFrameGravity(frameGravity);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    int32_t resultFrameGravity = -1;
    ret = bq->GetFrameGravity(resultFrameGravity);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(resultFrameGravity, frameGravity);
}

/*
* Function: SetFixedRotation and GetFixedRotation
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetFixedRotation and check value
*                  2. call GetFixedRotation and check value
*/
HWTEST_F(BufferQueueTest, SetFixedRotation001, TestSize.Level0)
{
    int32_t fixedRotation = 1;
    GSError ret = bq->SetFixedRotation(fixedRotation);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    int32_t resultFixedRotation = -1;
    ret = bq->GetFixedRotation(resultFixedRotation);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(resultFixedRotation, fixedRotation);
}

/*
* Function: GetLastFlushedDesiredPresentTimeStamp
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetLastFlushedDesiredPresentTimeStamp and check value
*/
HWTEST_F(BufferQueueTest, GetLastFlushedDesiredPresentTimeStamp001, TestSize.Level0)
{
    int64_t timeStampValue = 100000;
    bq->lastFlushedDesiredPresentTimeStamp_ = timeStampValue;
    int64_t result = 0;
    GSError ret = bq->GetLastFlushedDesiredPresentTimeStamp(result);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(result, timeStampValue);
}

/*
* Function: GetFrontDesiredPresentTimeStamp
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetFrontDesiredPresentTimeStamp and check value
*/
HWTEST_F(BufferQueueTest, GetFrontDesiredPresentTimeStamp001, Function | MediumTest | Level2)
{
    int64_t result = 0;
    bool isAutoTimeStamp = false;
    bq->dirtyList_.clear();
    GSError ret = bq->GetFrontDesiredPresentTimeStamp(result, isAutoTimeStamp);
    ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER);
    ASSERT_EQ(result, 0);
}


/*
* Function: GetFrontDesiredPresentTimeStamp
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetFrontDesiredPresentTimeStamp and check value
*/
HWTEST_F(BufferQueueTest, GetFrontDesiredPresentTimeStamp002, Function | MediumTest | Level2)
{
    int64_t timeStampValue = 100;
    bool isAutoTimeStamp = false;
    int64_t result = -1;
    bq->dirtyList_.clear();
    bq->bufferQueueCache_.clear();
    uint32_t seqId = 100;
    bq->dirtyList_.push_back(seqId);
    bq->bufferQueueCache_[seqId].desiredPresentTimestamp = timeStampValue;
    bq->bufferQueueCache_[seqId].isAutoTimestamp = isAutoTimeStamp;
    GSError ret = bq->GetFrontDesiredPresentTimeStamp(result, isAutoTimeStamp);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(result, timeStampValue);
}

/*
* Function: GetFrontDesiredPresentTimeStamp
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetFrontDesiredPresentTimeStamp and check value
*/
HWTEST_F(BufferQueueTest, GetFrontDesiredPresentTimeStamp003, Function | MediumTest | Level2)
{
    std::unique_lock<std::mutex> lock;
    int64_t timeStampValue1 = 100;
    bool isAutoTimeStamp1 = false;
    int64_t timeStampValue2 = 200;
    bool isAutoTimeStamp2 = true;
    bq->ClearLocked(lock);
    uint32_t seqId1 = 100;
    uint32_t seqId2 = 200;
    bq->dirtyList_.push_back(seqId1);
    bq->dirtyList_.push_back(seqId2);
    bq->bufferQueueCache_[seqId1].desiredPresentTimestamp = timeStampValue1;
    bq->bufferQueueCache_[seqId1].isAutoTimestamp = isAutoTimeStamp1;
    bq->bufferQueueCache_[seqId2].desiredPresentTimestamp = timeStampValue2;
    bq->bufferQueueCache_[seqId2].isAutoTimestamp = isAutoTimeStamp2;
    int64_t result = -1;
    bool isAutoTimeStamp = false;
    GSError ret = bq->GetFrontDesiredPresentTimeStamp(result, isAutoTimeStamp);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(result, timeStampValue1);
}

/*
* Function: GetBufferSupportFastCompose
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetBufferSupportFastCompose and check value
*/
HWTEST_F(BufferQueueTest, GetBufferSupportFastCompose001, TestSize.Level0)
{
    bool supportFastCompose = true;
    bq->bufferSupportFastCompose_ = supportFastCompose;
    bool result = false;
    GSError ret = bq->GetBufferSupportFastCompose(result);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(result, supportFastCompose);
}

/*
* Function: RegisterProducerPropertyListener
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RegisterProducerPropertyListener and check value
*/
HWTEST_F(BufferQueueTest, RegisterProducerPropertyListener001, TestSize.Level0)
{
    bool producerId = 6;
    OnReleaseFunc onBufferRelease = nullptr;
    sptr<IProducerListener> listener = new BufferReleaseProducerListener(onBufferRelease);
    std::map<uint64_t, sptr<IProducerListener>> propertyChangeListeners_ = {{producerId, listener}};
    GSError ret = bq->RegisterProducerPropertyListener(listener, producerId);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: UnRegisterProducerPropertyListener
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call UnRegisterProducerPropertyListener and check value
*/
HWTEST_F(BufferQueueTest, UnRegisterProducerPropertyListener001, TestSize.Level0)
{
    bool producerId = 6;
    OnReleaseFunc onBufferRelease = nullptr;
    sptr<IProducerListener> listener = new BufferReleaseProducerListener(onBufferRelease);
    std::map<uint64_t, sptr<IProducerListener>> propertyChangeListeners_ = {{producerId, listener}};
    GSError ret = bq->UnRegisterProducerPropertyListener(producerId);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
* Function: SetTransformHint
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetTransformHint and check value
*/
HWTEST_F(BufferQueueTest, SetTransformHint001, TestSize.Level0)
{
    GraphicTransformType transformHint = GraphicTransformType::GRAPHIC_ROTATE_90;
    uint64_t producerId = 0;
    EXPECT_EQ(bq->SetTransformHint(transformHint, producerId), GSERROR_OK);
    transformHint = GraphicTransformType::GRAPHIC_ROTATE_NONE;
    ASSERT_EQ(bq->SetTransformHint(transformHint, producerId), OHOS::GSERROR_OK);
}

/*
* Function: NotifyLayerCreated
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register producer property listener
*                  2. call NotifyLayerStateChanged repeatedly
*                  3. verify listener receives every state event
*/
HWTEST_F(BufferQueueTest, NotifyLayerStateChanged001, TestSize.Level0)
{
    constexpr uint64_t producerId = 7;
    std::vector<LayerStateChange> results;
    sptr<IProducerListener> listener = new LayerStateChangedProducerListenerTest(results);

    GSError ret = bq->RegisterProducerPropertyListener(listener, producerId);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->NotifyLayerStateChanged(LayerStateChange::AVAILABLE);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->NotifyLayerStateChanged(LayerStateChange::UNAVAILABLE);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0], LayerStateChange::AVAILABLE);
    EXPECT_EQ(results[1], LayerStateChange::UNAVAILABLE);
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: producer calls PreAllocBuffers and check the ret
 *                  2. operation: producer sends invalid width/height/format/allocBufferCount config to bufferQueue
 *                  3. result: bufferQueue return GSERROR_INVALID_ARGUMENTS
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers001, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(3), GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x0,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    uint32_t allocBufferCount = 3;
    GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 0);

    requestConfigTmp = {
        .width = 0x100,
        .height = 0x0,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 0);

    requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_BUTT,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 0);

    requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    allocBufferCount = 0;
    ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 0);
    bqTmp = nullptr;
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: producer calls PreAllocBuffers and check the ret
 *                  2. operation: producer sends valid width/height/format/allocBufferCount config to bufferQueue
 *                  3. result: bufferQueue return GSERROR_OK
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers002, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(3), GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    uint32_t allocBufferCount = 3;
    GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 3);
    bqTmp = nullptr;
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: producer calls PreAllocBuffers and check the ret
 *                  2. operation: producer sends valid width/height/format/allocBufferCount and larger allocBufferCount
 *                       than empty bufferQueueSize config to bufferQueue
 *                  3. result: bufferQueue return GSERROR_OK
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers003, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(1), GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    uint32_t allocBufferCount = 3;
    GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 1);
    bqTmp = nullptr;
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: producer calls PreAllocBuffers and check the ret
 *                  2. operation: producer sends all usage type
 *                  3. result: bufferQueue return GSERROR_OK
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers004, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(1), GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
    };

    uint32_t allocBufferCount = 3;
    std::vector<SurfaceBufferUsage> bufferUsages = {
        SurfaceBufferUsage::BUFFER_USAGE_CPU_READ,
        SurfaceBufferUsage::BUFFER_USAGE_CPU_WRITE,
        SurfaceBufferUsage::BUFFER_USAGE_MEM_MMZ,
        SurfaceBufferUsage::BUFFER_USAGE_MEM_DMA,
        SurfaceBufferUsage::BUFFER_USAGE_MEM_SHARE,
        SurfaceBufferUsage::BUFFER_USAGE_MEM_MMZ_CACHE,
        SurfaceBufferUsage::BUFFER_USAGE_MEM_FB,
        SurfaceBufferUsage::BUFFER_USAGE_ASSIGN_SIZE,
        SurfaceBufferUsage::BUFFER_USAGE_HW_RENDER,
        SurfaceBufferUsage::BUFFER_USAGE_HW_TEXTURE,
        SurfaceBufferUsage::BUFFER_USAGE_HW_COMPOSER,
        SurfaceBufferUsage::BUFFER_USAGE_PROTECTED,
        SurfaceBufferUsage::BUFFER_USAGE_CAMERA_READ,
        SurfaceBufferUsage::BUFFER_USAGE_CAMERA_WRITE,
        SurfaceBufferUsage::BUFFER_USAGE_VIDEO_ENCODER,
        SurfaceBufferUsage::BUFFER_USAGE_VIDEO_DECODER,
        SurfaceBufferUsage::BUFFER_USAGE_CPU_READ_OFTEN,
        SurfaceBufferUsage::BUFFER_USAGE_CPU_HW_BOTH,
        SurfaceBufferUsage::BUFFER_USAGE_ALIGNMENT_512,
        SurfaceBufferUsage::BUFFER_USAGE_DRM_REDRAW,
        SurfaceBufferUsage::BUFFER_USAGE_GRAPHIC_2D_ACCEL,
        SurfaceBufferUsage::BUFFER_USAGE_PREFER_NO_PADDING
    };

    for (const auto& bufferUsage : bufferUsages) {
        // 遍历不同的usage
        requestConfigTmp.usage = bufferUsage;
        GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);
        ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 1);
        bqTmp = nullptr;      
    }
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: producer calls PreAllocBuffers and check the ret
 *                  2. operation: producer sends valid width/height/format and larger allocBufferCount
 *                       than max bufferQueueSize config to bufferQueue
 *                  3. result: bufferQueue return GSERROR_OK
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers005, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    // max queue size为64
    EXPECT_EQ(bqTmp->SetQueueSize(64), GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    uint32_t allocBufferCount = 65;
    GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 64);
    bqTmp = nullptr;
}

/*
 * Function: PreAllocBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. preSetUp: set defaultUsage and call PreAllocBuffers
 *                  2. operation: call PreAllocBuffers with config that not contains defaultUsage
 *                  3. result: allocated buffer usage should contain defaultUsage
 */
HWTEST_F(BufferQueueTest, PreAllocBuffers006, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    EXPECT_EQ(bqTmp->SetQueueSize(3), GSERROR_OK);

    uint64_t defaultUsage = BUFFER_USAGE_CPU_READ;
    EXPECT_EQ(bqTmp->SetDefaultUsage(defaultUsage), GSERROR_OK);

    BufferRequestConfig requestConfigTmp = {
        .width = 0x100,
        .height = 0x100,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
    };
    uint32_t allocBufferCount = 3;
    GSError ret = bqTmp->PreAllocBuffers(requestConfigTmp, allocBufferCount);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ((bqTmp->bufferQueueCache_).size(), 3);

    uint64_t expectedUsage = requestConfigTmp.usage | defaultUsage;
    for (const auto &[id, ele] : bqTmp->bufferQueueCache_) {
        ASSERT_NE(ele.buffer, nullptr);
        ASSERT_EQ(ele.buffer->GetUsage(), expectedUsage);
    }

    bqTmp = nullptr;
}

/*
 * Function: MarkBufferReclaimableByIdLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call MarkBufferReclaimableByIdLocked and check value
 */
HWTEST_F(BufferQueueTest, MarkBufferReclaimableByIdLocked001, TestSize.Level0)
{
    for (const auto &[id, ele] : bq->bufferQueueCache_) {
        printf("seq: %u\n", id);
        bq->MarkBufferReclaimableByIdLocked(id);
        ASSERT_GT(bq->bufferQueueCache_.size(), 0);
    }
}

/*
 * Function: SetupNewBufferLockedAndAllocBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call SetupNewBufferLocked and AllocBuffer check ret
 */
HWTEST_F(BufferQueueTest, SetupNewBufferLockedAndAllocBuffer001, TestSize.Level0)
{
    BufferRequestConfig requestConfig = {
        .width = 0x100,
        .height = 0x100,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 0,
    };
    BufferRequestConfig updateConfig = {
        .width = 0,
        .height = 0,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 0,
    };
    IBufferProducer::RequestBufferReturnValue retval;
    sptr<SurfaceBuffer> buffer = SurfaceBuffer::Create();
    std::mutex mutex;
    std::unique_lock<std::mutex> lock(mutex);
    EXPECT_EQ(bq->SetupNewBufferLocked(buffer, bedata, updateConfig, requestConfig,
        retval, lock), SURFACE_ERROR_UNKOWN);
}

/*
 * Function: AcquireLppBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call AcquireLppBuffer
 */
HWTEST_F(BufferQueueTest, AcquireLppBuffer001, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = nullptr;
    sptr<SyncFence> acquireFence = SyncFence::InvalidFence();
    int64_t timestamp = 0;
    std::vector<Rect> damage;
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
 
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_VIDEO;
    tmpBq->lppSlotInfo_ = nullptr;
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_TYPE_ERROR);
 
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = nullptr;
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_TYPE_ERROR);
 
    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = -1, .writeOffset = -1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30, .isStopShbDraw = 0};
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_INVALID_ARGUMENTS);

    uint32_t seqId1 = 100;
    uint32_t seqId2 = 101;
    uint32_t seqId3 = 102;
    BufferElement ele = {
        .buffer = nullptr, .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[seqId1] = ele;
    tmpBq->bufferQueueCache_[seqId2] = ele;
    tmpBq->bufferQueueCache_[seqId3] = ele;
    BufferSlot* slot = new BufferSlot();
    tmpBq->lppFenceMap_[seqId1] = slot;
    tmpBq->lppFenceMap_[seqId2] = slot;
    tmpBq->lppFenceMap_[seqId3] = slot;
    tmpBq->lppSlotInfo_->readOffset = 0;
    tmpBq->lppSlotInfo_->writeOffset = 1;
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_NO_BUFFER);

    tmpBq->lppFenceMap_.clear();
    tmpBq->bufferQueueCache_.clear();
    tmpBq->lppSlotInfo_->writeOffset = 0;
    tmpBq->lastLppWriteOffset_ = 0;
    tmpBq->lastLppWriteTimestamp_ = 1000;
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_NO_BUFFER);

    tmpBq->lastLppWriteTimestamp_ = 0;
    ASSERT_EQ(tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage), OHOS::GSERROR_NO_BUFFER);

    tmpBq->lastLppWriteTimestamp_ = 0;
    ele.buffer = SurfaceBuffer::Create();
    tmpBq->bufferQueueCache_[100] = ele;
    delete slot;
    slot = nullptr;
    delete tmpBq->lppSlotInfo_;
    tmpBq->lppSlotInfo_ = nullptr;
}

/**
 * @tc.name: AcquireLppBuffer_LastWriteOffsetNegative
 * @tc.desc: Test when lastLppWriteOffset_ < 0
 * @tc.type: FUNC
 * @tc.require:
 */
HWTEST_F(BufferQueueTest, AcquireLppBuffer_LastWriteOffsetNegative, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = nullptr;
    sptr<SyncFence> acquireFence = SyncFence::InvalidFence();
    int64_t timestamp = 0;
    std::vector<Rect> damage;
    sptr<BufferQueue> tmpBq = new BufferQueue("test");

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = 0, .writeOffset = 1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30, .isStopShbDraw = false};
    BufferElement ele = {
        .buffer = SurfaceBuffer::Create(), .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[100] = ele;
    BufferSlot* slot = new BufferSlot();
    tmpBq->lppFenceMap_[100] = slot;
    tmpBq->lastLppWriteOffset_ = -1;

    GSError ret = tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    delete slot;
    delete tmpBq->lppSlotInfo_;
    tmpBq->lppSlotInfo_ = nullptr;
}

/**
 * @tc.name: AcquireLppBuffer_LastWriteOffsetExceed
 * @tc.desc: Test when lastLppWriteOffset_ >= LPP_SLOT_SIZE
 * @tc.type: FUNC
 * @tc.require:
 */
HWTEST_F(BufferQueueTest, AcquireLppBuffer_LastWriteOffsetExceed, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = nullptr;
    sptr<SyncFence> acquireFence = SyncFence::InvalidFence();
    int64_t timestamp = 0;
    std::vector<Rect> damage;
    sptr<BufferQueue> tmpBq = new BufferQueue("test");

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = 0, .writeOffset = 1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30, .isStopShbDraw = false};
    BufferElement ele = {
        .buffer = SurfaceBuffer::Create(), .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[100] = ele;
    BufferSlot* slot = new BufferSlot();
    tmpBq->lppFenceMap_[100] = slot;
    tmpBq->lastLppWriteOffset_ = 8 + 10;

    GSError ret = tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    delete slot;
    delete tmpBq->lppSlotInfo_;
    tmpBq->lppSlotInfo_ = nullptr;
}

/**
 * @tc.name: AcquireLppBuffer_LastWriteOffsetValid
 * @tc.desc: Test when lastLppWriteOffset_ in valid range
 * @tc.type: FUNC
 * @tc.require:
 */
HWTEST_F(BufferQueueTest, AcquireLppBuffer_LastWriteOffsetValid, TestSize.Level0)
{
    sptr<SurfaceBuffer> buffer = nullptr;
    sptr<SyncFence> acquireFence = SyncFence::InvalidFence();
    int64_t timestamp = 0;
    std::vector<Rect> damage;
    sptr<BufferQueue> tmpBq = new BufferQueue("test");

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = 0, .writeOffset = 1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30, .isStopShbDraw = false};
    BufferElement ele = {
        .buffer = SurfaceBuffer::Create(), .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[100] = ele;
    BufferSlot* slot = new BufferSlot();
    tmpBq->lppFenceMap_[100] = slot;
    tmpBq->lastLppWriteOffset_ = 0;

    GSError ret = tmpBq->AcquireLppBuffer(buffer, acquireFence, timestamp, damage);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    delete slot;
    delete tmpBq->lppSlotInfo_;
    tmpBq->lppSlotInfo_ = nullptr;
}

/*
 * Function: SetLppShareFd
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call SetLppShareFd
 */
HWTEST_F(BufferQueueTest, SetLppShareFd001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    int fd = -1;
    bool state = true;
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_DEFAULT;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_TYPE_ERROR);

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = nullptr;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_INVALID_ARGUMENTS);

    state = false;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_OK);
}
 
/*
 * Function: SetLppShareFd
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call SetLppShareFd
 */
HWTEST_F(BufferQueueTest, SetLppShareFd002, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    bool state = true;
    int fd = open("/dev/lpptest", O_RDWR | O_CREAT, static_cast<mode_t>(0600));
    ASSERT_NE(fd, -1);
    int64_t fileSize = static_cast<int64_t>(tmpBq->GetUniqueId() & 0xFFFFFFFF) * (0x10000);
    ASSERT_NE(ftruncate(fd, fileSize), -1);
 
    tmpBq->lppSlotInfo_ = nullptr;
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_OK);
    state = false;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_OK);
    close(fd);

    state = true;
    fd = open("/dev/lpptest", O_RDWR | O_CREAT, static_cast<mode_t>(0600));
    ASSERT_NE(fd, -1);
    ASSERT_NE(ftruncate(fd, fileSize), -1);
    tmpBq->lppSlotInfo_ = nullptr;
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    ASSERT_EQ(tmpBq->SetLppShareFd(fd, state), OHOS::GSERROR_OK);
    ASSERT_EQ(tmpBq->SetLppShareFd(-1, state), OHOS::GSERROR_INVALID_ARGUMENTS);
    close(fd);
}

/**
 * @tc.name: SetLppShareFd_FdNegative
 * @tc.desc: Test SetLppShareFd when fd < 0
 * @tc.type: FUNC
 * @tc.require:
 */
HWTEST_F(BufferQueueTest, SetLppShareFd_FdNegative, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = nullptr;

    int fd = -1;
    bool state = true;
    GSError ret = tmpBq->SetLppShareFd(fd, state);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
}

/**
 * Function: FlushLppBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call FlushLppBuffer
 */
HWTEST_F(BufferQueueTest, FlushLppBuffer001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    ASSERT_NE(tmpBq, nullptr);
    tmpBq->FlushLppBuffer();
    ASSERT_TRUE(tmpBq->dirtyList_.empty());
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = 0,
        .writeOffset = 1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30,
        .isStopShbDraw = 0};
    tmpBq->isRsDrawLpp_ = false;
    BufferElement ele = {
        .buffer = SurfaceBuffer::Create(), .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[100] = ele;
    tmpBq->FlushLppBuffer();
    ASSERT_TRUE(tmpBq->dirtyList_.empty());
}
/*
 * Function: SetLppDrawSource
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call SetLppDrawSource
 */
HWTEST_F(BufferQueueTest, SetLppDrawSource001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    bool isShbDrawLpp = false;
    bool isRsDrawLpp = false;
    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_DEFAULT;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_TYPE_ERROR);

    tmpBq->sourceType_ = OHSurfaceSource::OH_SURFACE_SOURCE_LOWPOWERVIDEO;
    tmpBq->lppSlotInfo_ = nullptr;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_TYPE_ERROR);

    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = 0,
        .writeOffset = 1,
        .slot = {{.seqId = 100, .timestamp = 1000, .crop = {1, 2, 3, 4}}},
        .frameRate = 30,
        .isStopShbDraw = 0};
    tmpBq->lppSkipCount_ = 11;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_OUT_OF_RANGE);

    tmpBq->lppSkipCount_ = 0;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_OK);

    isShbDrawLpp = true;
    tmpBq->lppSlotInfo_->isStopShbDraw = 1;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_NO_CONSUMER);

    tmpBq->lppSlotInfo_->isStopShbDraw = 0;
    tmpBq->lastLppWriteOffset_ = 0;
    tmpBq->lastRsToShbWriteOffset_ = 0;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_NO_CONSUMER);

    tmpBq->lastRsToShbWriteOffset_ = -1;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_NO_CONSUMER);

    tmpBq->lastRsToShbWriteOffset_ = 0;
    tmpBq->lastLppWriteOffset_ = 3;
    ASSERT_EQ(tmpBq->SetLppDrawSource(isShbDrawLpp, isRsDrawLpp), OHOS::GSERROR_OK);
}

/*
 * Function: SetAlphaType
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call SetAlphaType
 */
HWTEST_F(BufferQueueTest, SetAlphaTypeTest, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    GraphicAlphaType alphaType = static_cast<GraphicAlphaType>(-1);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_INVALID_ARGUMENTS);

    alphaType = static_cast<GraphicAlphaType>(0);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_OK);

    alphaType = static_cast<GraphicAlphaType>(1);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_OK);

    alphaType = static_cast<GraphicAlphaType>(2);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_OK);

    alphaType = static_cast<GraphicAlphaType>(3);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_OK);

    alphaType = static_cast<GraphicAlphaType>(4);
    ASSERT_EQ(tmpBq->SetAlphaType(alphaType), OHOS::GSERROR_INVALID_ARGUMENTS);
}

/*
 * Function: GetAlphaType
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call GetAlphaType
 */
HWTEST_F(BufferQueueTest, GetAlphaTypeTest, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    GraphicAlphaType tmpAlphaType = static_cast<GraphicAlphaType>(1);
    ASSERT_EQ(tmpBq->SetAlphaType(tmpAlphaType), OHOS::GSERROR_OK);

    GraphicAlphaType alphaType;
    ASSERT_EQ(tmpBq->GetAlphaType(alphaType), OHOS::GSERROR_OK);
    ASSERT_EQ(alphaType, GraphicAlphaType::GRAPHIC_ALPHATYPE_OPAQUE);
}

/*
 * Function: DeleteBufferInCacheNoWaitForAllocatingState
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request a buffer so its seq is in cache (REQUESTED, not in freeList_)
 *                  2. inject the same seq into freeList_ to simulate the race where a concurrent
 *                     CancelBuffer/ReleaseBuffer pushed it during DeleteBufferInCache's wait window
 *                  3. call DeleteBufferInCacheNoWaitForAllocatingState and verify the seq is removed
 *                     from BOTH bufferQueueCache_ and freeList_ (no stale seq left behind)
 */
HWTEST_F(BufferQueueTest, DeleteBufferInCacheNoWaitRace001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);

    IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(bq->RequestBuffer(requestConfig, bedata, retval), GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);
    uint32_t seq = retval.sequence;
    ASSERT_NE(bq->bufferQueueCache_.find(seq), bq->bufferQueueCache_.end());
    ASSERT_EQ(bq->freeList_.size(), 0u);

    bq->freeList_.push_back(seq);
    ASSERT_EQ(bq->freeList_.size(), 1u);

    bq->DeleteBufferInCacheNoWaitForAllocatingState(seq);
    ASSERT_EQ(bq->bufferQueueCache_.find(seq), bq->bufferQueueCache_.end());
    ASSERT_EQ(bq->freeList_.size(), 0u);

    bq->CleanCache(false, nullptr);
}

/*
 * Function: SetIsPriorityAlloc
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call SetIsPriorityAlloc and check value
 */
HWTEST_F(BufferQueueTest, SetIsPriorityAlloc001, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testTmp");
    ASSERT_EQ(bqTmp->SetQueueSize(1), GSERROR_OK);

    bqTmp->SetIsPriorityAlloc(true);
    ASSERT_EQ(bqTmp->isPriorityAlloc_, true);
    bqTmp->SetIsPriorityAlloc(false);
    bqTmp = nullptr;
}

/*
 * Function: SetIsPriorityAlloc
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call SetIsPriorityAlloc and check value
 */
HWTEST_F(BufferQueueTest, SetIsPriorityAlloc002, TestSize.Level0)
{
    sptr<BufferQueue> bqTest = new BufferQueue("test");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    bqTest->RegisterConsumerListener(listener);

    IBufferProducer::RequestBufferReturnValue retval;
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;

    BufferRequestConfig requestConfigTest = {
        .width = 0x100,
        .height = 0x100,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 5000,
    };
    bqTest->SetQueueSize(3);
    bqTest->SetIsPriorityAlloc(true);
    // fisrt request buffer
    GSError ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_NE(retval.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 1);

    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);
    ASSERT_NE(retval1.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 2);
    // used buffer queue size is max
    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval2.sequence, 0);
    ASSERT_NE(retval2.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);
    
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bqTest->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval1.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval2.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);

    uint8_t *addr2 = reinterpret_cast<uint8_t*>(retval.buffer->GetVirAddr());
    ASSERT_NE(addr2, nullptr);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bqTest->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    // reuse
    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);
}

/*
 * Function: SetIsPriorityAlloc
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call SetIsPriorityAlloc and check value
 */
HWTEST_F(BufferQueueTest, SetIsPriorityAlloc003, TestSize.Level0)
{
    sptr<BufferQueue> bqTest = new BufferQueue("test");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    bqTest->RegisterConsumerListener(listener);

    IBufferProducer::RequestBufferReturnValue retval;
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;

    BufferRequestConfig requestConfigTest = {
        .width = 0x100,
        .height = 0x100,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 5000,
    };
    bqTest->SetQueueSize(3);
    bqTest->SetIsPriorityAlloc(false);
    // fisrt request buffer
    GSError ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_NE(retval.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 1);

    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);
    ASSERT_NE(retval1.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 2);
    // used buffer queue size is max
    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval2.sequence, 0);
    ASSERT_NE(retval2.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);
    
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bqTest->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval1.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval2.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);

    uint8_t *addr2 = reinterpret_cast<uint8_t*>(retval.buffer->GetVirAddr());
    ASSERT_NE(addr2, nullptr);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bqTest->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    // reuse
    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_EQ(retval.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);
}

/*
 * Function: SetProducerCanDrop
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call SetProducerCanDrop and check value
 */
HWTEST_F(BufferQueueTest, SetProducerCanDrop001, TestSize.Level0)
{
    sptr<BufferQueue> bqTest = new BufferQueue("test");
    sptr<IBufferConsumerListener> listener = new BufferConsumerListener();
    bqTest->RegisterConsumerListener(listener);

    IBufferProducer::RequestBufferReturnValue retval;
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;

    BufferRequestConfig requestConfigTest = {
        .width = 0x100,
        .height = 0x100,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 5000,
    };
    bqTest->SetQueueSize(3);
    bqTest->SetProducerCanDrop(true);
    bqTest->SetRequestBufferNoblockMode(true);
    // fisrt request buffer
    GSError ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval.sequence, 0);
    ASSERT_NE(retval.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 1);

    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval1.sequence, 0);
    ASSERT_NE(retval1.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 2);
    // used buffer queue size is max
    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(retval2.sequence, 0);
    ASSERT_NE(retval2.buffer, nullptr);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bqTest->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_NE(ret, OHOS::GSERROR_OK);

    ret = bqTest->FlushBuffer(retval2.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bqTest->GetUsedSize(), 3);

    ret = bqTest->RequestBuffer(requestConfigTest, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/*
 * Function: CheckLppFenceLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call CheckLppFenceLocked
 */
HWTEST_F(BufferQueueTest, CheckLppFenceLocked001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    tmpBq->lppSlotInfo_ = nullptr;
    ASSERT_EQ(tmpBq->CheckLppFenceLocked(), false);

    tmpBq->lppSlotInfo_ = new LppSlotInfo{.readOffset = -1, .writeOffset = -1,
        .slot = {{.seqId = 100, .timestamp = 1000, .isRsUsing = 1, .crop = {1, 2, 3, 4}}},
        .frameRate = 30, .isStopShbDraw = 0};
    tmpBq->lppFenceMap_[100] = nullptr;
    ASSERT_EQ(tmpBq->CheckLppFenceLocked(), true);

    tmpBq->lppFenceMap_[100] =  &(tmpBq->lppSlotInfo_->slot[0]);
    BufferElement ele = {
        .buffer = SurfaceBuffer::Create(), .state = BUFFER_STATE_ACQUIRED, .isDeleting = false,
        .config = {}, .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[100] = ele;
    ASSERT_EQ(tmpBq->CheckLppFenceLocked(), true);

    ele.state = BUFFER_STATE_FLUSHED;
    ASSERT_EQ(tmpBq->CheckLppFenceLocked(), true);
}
/*
 * Function: SetLppBufferConfig
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call SetLppBufferConfig
 */
HWTEST_F(BufferQueueTest, SetLppBufferConfig001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    tmpBq->transform_ = GraphicTransformType::GRAPHIC_ROTATE_270;
    sptr<SurfaceBuffer> buffer = nullptr;
    std::vector<Rect> damages = {{.x = 0, .y = 0, .w = 0, .h = 0}};
    BufferSlot slot;
    tmpBq->SetLppBufferConfig(buffer, damages, slot);
    ASSERT_EQ(damages[0].w, 0);

    buffer = SurfaceBuffer::Create();
    tmpBq->SetLppBufferConfig(buffer, damages, slot);
    ASSERT_EQ(buffer->GetSurfaceBufferTransform(), GraphicTransformType::GRAPHIC_ROTATE_270);
}

/*
 * Function: RequestBuffersForListenerLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call RequestBuffersForListenerLocked
 */
HWTEST_F(BufferQueueTest, RequestBuffersForListenerLocked001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    bq->CleanCache(false, nullptr);
    bq->isOnReleaseBufferWithSequenceAndFence_ = true;
    bq->SetIsPriorityAlloc(true);
    std::vector<std::pair<uint32_t, sptr<SyncFence>>> requestBuffersAndFences;
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        bq->RequestBuffersForListenerLocked(requestBuffersAndFences, lock);
        ASSERT_EQ(requestBuffersAndFences.size(), 0);
        auto ret = bq->RequestBufferLocked(requestConfig, bedata, retval, lock, true);
        ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER);
        bq->RegisterProducerReleaseListener(nullptr, true);
        ret = bq->SetProducerCacheCleanFlagLocked(true, lock);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);

        ret = bq->RequestBuffer(requestConfig, bedata, retval);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);

        sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
        ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);

        ret = bq->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);

        sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
        ret = bq->ReleaseBuffer(retval.buffer, releaseFence);
        ASSERT_EQ(ret, OHOS::GSERROR_OK);
    }
    bq->UnRegisterProducerReleaseListener();
    bq->CleanCache(false, nullptr);
}

/*
 * Function: RequestBuffersForListenerLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call RequestBuffersForListenerLocked
 */
HWTEST_F(BufferQueueTest, RequestBuffersForListenerLocked002, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    bq->CleanCache(false, nullptr);

    auto ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    bq->isOnReleaseBufferWithSequenceAndFence_ = true;
    bq->SetIsPriorityAlloc(true);
    std::vector<std::pair<uint32_t, sptr<SyncFence>>> requestBuffersAndFences;
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        BufferRequestConfig requestConfigTmp = {
            .width = 0x200,
            .height = 0x200,
            .strideAlignment = 0x8,
            .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
            .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
            .timeout = 0,
        };
        ret = bq->ReuseBuffer(requestConfigTmp, bedata, retval, lock, true);
        ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER);
        bq->producerCacheClean_ = true;
        ret = bq->ReuseBuffer(requestConfig, bedata, retval, lock, true);
        ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER);
        bq->producerCacheClean_ = false;
    }

    bq->UnRegisterProducerReleaseListener();
    bq->CleanCache(false, nullptr);
}

/*
 * Function: ReleaseBufferLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call ReleaseBufferLocked
 */
HWTEST_F(BufferQueueTest, RequestBuffersForListenerLocked003, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    sptr<IRemoteObject> obj = nullptr;
    sptr<IProducerListener> listener = new ProducerListenerProxy(obj);
    bq->RegisterProducerReleaseListener(listener, true);

    std::vector<std::pair<uint32_t, sptr<SyncFence>>> requestBuffersAndFences;
    auto ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    requestBuffersAndFences.push_back(std::make_pair(retval.sequence, retval.fence));
    requestBuffersAndFences.push_back(std::make_pair(0, nullptr));
    bq->OnReleaseBufferWithSequenceAndFence(listener, requestBuffersAndFences);
    auto iter = bq->bufferQueueCache_.find(retval.sequence);
    ASSERT_NE(iter, bq->bufferQueueCache_.end());
    ASSERT_EQ(iter->second.state, 0);
    bq->UnRegisterProducerReleaseListener();
    bq->CleanCache(false, nullptr);
}

/*
 * Function: ReleaseBufferLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call ReleaseBufferLocked
 */
HWTEST_F(BufferQueueTest, RequestBuffersForListenerLocked004, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;
    sptr<BufferExtraData> bedata3;
    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    BufferRequestConfig requestConfigTmp = {
        .width = 0x200,
        .height = 0x200,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 0,
    };
    ret = bq->RequestBuffer(requestConfigTmp, bedata3, retval3);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->CancelBuffer(retval1.sequence, bedata1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->CancelBuffer(retval2.sequence, bedata2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->CancelBuffer(retval3.sequence, bedata3);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    bq->freeList_.push_back(0);
    std::vector<std::pair<uint32_t, sptr<SyncFence>>> requestBuffersAndFences;
    {
        std::mutex mutex;
        std::unique_lock<std::mutex> lock(mutex);
        bq->RequestBuffersForListenerLocked(requestBuffersAndFences, lock);
        ASSERT_EQ(requestBuffersAndFences.size(), 3);
    }
    bq->UnRegisterProducerReleaseListener();
    bq->CleanCache(false, nullptr);
}

/*
 * Function: ReleaseBufferLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call ReleaseBufferLocked
 */
HWTEST_F(BufferQueueTest, ReleaseBufferLocked001, TestSize.Level0)
{
    IBufferProducer::RequestBufferReturnValue retval;
    std::mutex mutex;
    std::unique_lock<std::mutex> lock(mutex);
    sptr<SyncFence> fence = nullptr;
    sptr<SurfaceBuffer> buffer = new SurfaceBufferImpl();
    std::vector<std::shared_ptr<BufferQueue::WaitNotifyEntry>> waitNotifyListeners;
    auto ret = bq->ReleaseBufferLocked(buffer, fence, lock, waitNotifyListeners);
    ASSERT_EQ(ret, OHOS::SURFACE_ERROR_BUFFER_NOT_INCACHE);

    ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->ReleaseBuffer(retval.buffer, releaseFence);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
}

/**
 * Function: IsCached
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: call IsCached
 */
HWTEST_F(BufferQueueTest, IsCached001, TestSize.Level0)
{
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    auto buffer = SurfaceBuffer::Create();
    auto bufferSeqNum = buffer->GetSeqNum();
    EXPECT_FALSE(tmpBq->IsCached(bufferSeqNum));

    BufferElement ele = {
        .buffer = buffer,
        .state = BUFFER_STATE_ACQUIRED,
        .isDeleting = false,
        .config = {},
        .fence = SyncFence::InvalidFence()};
    tmpBq->bufferQueueCache_[bufferSeqNum] = ele;
    EXPECT_TRUE(tmpBq->IsCached(bufferSeqNum));
}

/*
 * Function: SetDropFrameLevel001
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test SetDropFrameLevel with valid value
 */
HWTEST_F(BufferQueueTest, SetDropFrameLevel001, TestSize.Level0)
{
    GSError ret = bq->SetDropFrameLevel(2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bq->dropFrameLevel_, 2);
}

/*
 * Function: SetDropFrameLevel002
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test SetDropFrameLevel with zero (no drop)
 */
HWTEST_F(BufferQueueTest, SetDropFrameLevel002, TestSize.Level0)
{
    GSError ret = bq->SetDropFrameLevel(0);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_EQ(bq->dropFrameLevel_, 0);
}

/*
 * Function: SetDropFrameLevel003
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test SetDropFrameLevel with negative value (should fail)
 */
HWTEST_F(BufferQueueTest, SetDropFrameLevel003, TestSize.Level0)
{
    GSError ret = bq->SetDropFrameLevel(-1);
    ASSERT_EQ(ret, OHOS::GSERROR_INVALID_ARGUMENTS);
}

/*
 * Function: DropBuffersByLevel001
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test DropBuffersByLevel with level=0 (no drop)
 */
HWTEST_F(BufferQueueTest, DropBuffersByLevel001, TestSize.Level0)
{
    // Clean up state from previous tests
    bq->CleanCache(false, nullptr);

    // Ensure queue size is sufficient for test
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;

    // Produce 2 buffers
    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    // Set drop level to 0 (no drop)
    bq->SetDropFrameLevel(0);
    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Call DropBuffersByLevel
    std::vector<BufferAndFence> dropBuffers;
    bq->DropBuffersByLevel(dropBuffers);

    // Should not drop any buffers
    ASSERT_EQ(dropBuffers.size(), 0);
    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Cleanup
    bq->CleanCache(false, nullptr);
}

/*
 * Function: DropBuffersByLevel002
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test DropBuffersByLevel with level=1 (keep latest 1, drop 1)
 */
HWTEST_F(BufferQueueTest, DropBuffersByLevel002, TestSize.Level0)
{
    // Clean up state from previous tests
    bq->CleanCache(false, nullptr);

    // Ensure queue size is sufficient for test
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;

    // Produce 2 buffers
    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Set drop level to 1 (keep latest 1)
    bq->SetDropFrameLevel(1);

    // Call DropBuffersByLevel
    std::vector<BufferAndFence> dropBuffers;
    bq->DropBuffersByLevel(dropBuffers);

    // Should drop 1 buffer (oldest)
    ASSERT_EQ(dropBuffers.size(), 1);
    ASSERT_EQ(bq->dirtyList_.size(), 1);

    // Cleanup
    bq->ReleaseDropBuffers(dropBuffers);
    ASSERT_EQ(bq->bufferQueueCache_[retval1.sequence].state, BUFFER_STATE_RELEASED);
    ASSERT_EQ(bq->freeList_.size(), 1);
    bq->CleanCache(false, nullptr);
}

/*
 * Function: DropBuffersByLevel003
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test DropBuffersByLevel with level >= available count (no drop)
 */
HWTEST_F(BufferQueueTest, DropBuffersByLevel003, TestSize.Level0)
{
    // Clean up state from previous tests
    bq->CleanCache(false, nullptr);

    // Ensure queue size is sufficient for test
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;

    // Produce 2 buffers
    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Set drop level to 5 (greater than available count)
    bq->SetDropFrameLevel(5);

    // Call DropBuffersByLevel
    std::vector<BufferAndFence> dropBuffers;
    bq->DropBuffersByLevel(dropBuffers);

    // Should not drop any buffers
    ASSERT_EQ(dropBuffers.size(), 0);
    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Cleanup
    bq->CleanCache(false, nullptr);
}

/*
 * Function: DropBuffersByLevel004
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test DropBuffersByLevel with multiple buffers
 */
HWTEST_F(BufferQueueTest, DropBuffersByLevel004, TestSize.Level0)
{
    // Clean up state from previous tests
    bq->CleanCache(false, nullptr);

    // Ensure queue size is sufficient for test (need 4 buffers)
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    IBufferProducer::RequestBufferReturnValue retval3;
    IBufferProducer::RequestBufferReturnValue retval4;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;
    sptr<BufferExtraData> bedata3;
    sptr<BufferExtraData> bedata4;

    // Produce 4 buffers
    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata3, retval3);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval3.sequence, bedata3, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata4, retval4);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval4.sequence, bedata4, acquireFence, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(bq->dirtyList_.size(), 4);

    // Set drop level to 2 (keep latest 2)
    bq->SetDropFrameLevel(2);

    // Call DropBuffersByLevel
    std::vector<BufferAndFence> dropBuffers;
    bq->DropBuffersByLevel(dropBuffers);

    // Should drop 2 oldest buffers
    ASSERT_EQ(dropBuffers.size(), 2);
    ASSERT_EQ(bq->dirtyList_.size(), 2);

    // Verify remaining buffers are the latest 2
    auto it = bq->dirtyList_.begin();
    ASSERT_EQ(*it, retval3.sequence);
    ++it;
    ASSERT_EQ(*it, retval4.sequence);

    // Cleanup
    bq->ReleaseDropBuffers(dropBuffers);
    ASSERT_EQ(bq->bufferQueueCache_[retval1.sequence].state, BUFFER_STATE_RELEASED);
    ASSERT_EQ(bq->bufferQueueCache_[retval2.sequence].state, BUFFER_STATE_RELEASED);
    ASSERT_EQ(bq->freeList_.size(), 2);
    bq->CleanCache(false, nullptr);
}

/*
 * Function: DropBuffersByLevel005
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Drop by level with present timestamp, ensure dropped buffer is released on early return.
 */
HWTEST_F(BufferQueueTest, DropBuffersByLevel005, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    sptr<BufferExtraData> bedata1;
    sptr<BufferExtraData> bedata2;

    auto ret = bq->RequestBuffer(requestConfig, bedata1, retval1);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    BufferFlushConfigWithDamages localFlushConfig = flushConfig;
    localFlushConfig.desiredPresentTimestamp = 1000000000;
    localFlushConfig.timestamp = 0;
    ret = bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, localFlushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ret = bq->RequestBuffer(requestConfig, bedata2, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ret = bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, localFlushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);

    ASSERT_EQ(bq->dirtyList_.size(), 2);

    bq->SetDropFrameLevel(1);
    IConsumerSurface::AcquireBufferReturnValue returnValue;
    ret = bq->AcquireBuffer(returnValue, 500000000, false);
    ASSERT_EQ(ret, OHOS::GSERROR_NO_BUFFER_READY);

    ASSERT_EQ(bq->dirtyList_.size(), 1);
    ASSERT_EQ(bq->dirtyList_.front(), retval2.sequence);
    ASSERT_EQ(bq->freeList_.size(), 1);
    ASSERT_EQ(bq->bufferQueueCache_[retval1.sequence].state, BUFFER_STATE_RELEASED);

    bq->CleanCache(false, nullptr);
}

/*
 * Function: ReleaseDropBuffers001
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test ReleaseDropBuffers with empty input (no listener callback)
 */
HWTEST_F(BufferQueueTest, ReleaseDropBuffers001, TestSize.Level0)
{
    std::vector<BufferAndFence> dropBuffers;
    bq->ReleaseDropBuffers(dropBuffers);
    ASSERT_TRUE(dropBuffers.empty());
}

/*
 * Function: ReleaseDropBuffers002
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test ReleaseDropBuffers listener branch
 */
HWTEST_F(BufferQueueTest, ReleaseDropBuffers002, TestSize.Level0)
{
    bq->UnregisterConsumerListener();
    sptr<DropBufferListener> listener = new DropBufferListener();
    sptr<IBufferConsumerListener> listenerBase = listener;
    bq->RegisterConsumerListener(listenerBase);

    std::vector<BufferAndFence> dropBuffers;
    sptr<SurfaceBuffer> invalidBuffer = new SurfaceBufferImpl();
    dropBuffers.emplace_back(invalidBuffer, SyncFence::InvalidFence());

    bq->ReleaseDropBuffers(dropBuffers);
    ASSERT_EQ(listener->dropBufferCount, 1);

    bq->UnregisterConsumerListener();
    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    bq->RegisterConsumerListener(defaultListener);
}

/*
 * Function: ReleaseDropBuffers003
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: Test ReleaseDropBuffers listenerClazz branch
 */
HWTEST_F(BufferQueueTest, ReleaseDropBuffers003, TestSize.Level0)
{
    bq->UnregisterConsumerListener();
    DropBufferListenerClazz listenerClazz;
    bq->RegisterConsumerListener(&listenerClazz);

    std::vector<BufferAndFence> dropBuffers;
    sptr<SurfaceBuffer> invalidBuffer = new SurfaceBufferImpl();
    dropBuffers.emplace_back(invalidBuffer, SyncFence::InvalidFence());

    bq->ReleaseDropBuffers(dropBuffers);
    ASSERT_EQ(listenerClazz.dropBufferCount, 1);

    bq->UnregisterConsumerListener();
    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    bq->RegisterConsumerListener(defaultListener);
}

/*
* Function: SetBufferReallocFlag
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetBufferReallocFlag and RequestBuffer with new config
*                  2. verify buffer can be reallocated when fence fd is -1
*/
HWTEST_F(BufferQueueTest, SetBufferReallocFlag001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);
    
    uint32_t sequence = retval.sequence;
    cache[sequence] = retval.buffer;
    
    ret = bq->FlushBuffer(sequence, bedata, SyncFence::INVALID_FENCE, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    
    ret = bq->AcquireBuffer(retval.buffer, retval.fence, timestamp, damages);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    
    BufferRequestConfig newConfig = {
        .width = 0x2000,
        .height = 0x2000,
        .strideAlignment = 0x8,
        .format = GRAPHIC_PIXEL_FMT_RGBA_8888,
        .usage = BUFFER_USAGE_CPU_READ | BUFFER_USAGE_CPU_WRITE | BUFFER_USAGE_MEM_DMA,
        .timeout = 0,
    };
    
    ret = bq->ReleaseBuffer(retval.buffer, SyncFence::INVALID_FENCE);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    
    bq->SetBufferReallocFlag(true);
    
    IBufferProducer::RequestBufferReturnValue retval2;
    ret = bq->RequestBuffer(newConfig, bedata, retval2);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval2.buffer, nullptr);
    ASSERT_NE(retval2.sequence, sequence);
    
    bq->CleanCache(false, nullptr);
}

/*
* Function: SyncProducerCache
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: test SyncProducerCache with valid buffers in cache
*/
HWTEST_F(BufferQueueTest, SyncProducerCache001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_NE(retval.buffer, nullptr);
    
    ret = bq->FlushBuffer(retval.sequence, bedata, SyncFence::INVALID_FENCE, flushConfig);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    
    std::map<uint32_t, sptr<SurfaceBuffer>> buffers;
    ret = bq->SyncProducerCache(buffers);
    ASSERT_EQ(ret, OHOS::GSERROR_OK);
    ASSERT_GE(buffers.size(), 1u);
    
    bq->CleanCache(false, nullptr);
}

/*
* Function: CleanCacheBufferInfoMap001
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that needs buffer info
*                  2. Prepare acquired/non-acquired buffers in cache
*                  3. call CleanCache and check OnCleanCacheForBufferInfoMap callback
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);

    sptr<CleanCacheBufferInfoListener> cleanCacheListener = new CleanCacheBufferInfoListener(true);
    sptr<IBufferConsumerListener> listener = cleanCacheListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    constexpr uint32_t seqFlushed = 100;
    constexpr uint32_t seqAcquired = 101;
    bq->bufferQueueCache_[seqFlushed].buffer = new SurfaceBufferImpl(seqFlushed);
    bq->bufferQueueCache_[seqFlushed].state = BUFFER_STATE_FLUSHED;
    bq->bufferQueueCache_[seqFlushed].fence = SyncFence::INVALID_FENCE;
    bq->bufferQueueCache_[seqAcquired].buffer = new SurfaceBufferImpl(seqAcquired);
    bq->bufferQueueCache_[seqAcquired].state = BUFFER_STATE_ACQUIRED;
    bq->bufferQueueCache_[seqAcquired].fence = SyncFence::INVALID_FENCE;

    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoCallCount_, 1);
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoSize_, 2u);
    ASSERT_EQ(cleanCacheListener->acquiredInfoCount_, 1);
    ASSERT_EQ(cleanCacheListener->nonAcquiredInfoCount_, 1);
    ASSERT_EQ(cleanCacheListener->seqNums_.size(), 2u);
    ASSERT_NE(std::find(cleanCacheListener->seqNums_.begin(), cleanCacheListener->seqNums_.end(),
        seqFlushed), cleanCacheListener->seqNums_.end());
    ASSERT_NE(std::find(cleanCacheListener->seqNums_.begin(), cleanCacheListener->seqNums_.end(),
        seqAcquired), cleanCacheListener->seqNums_.end());
    ASSERT_TRUE(bq->bufferInfoMap_.empty());

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanCacheBufferInfoMap002
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that does not need buffer info
*                  2. call CleanCache and check OnCleanCacheForBufferInfoMap is not called
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap002, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);

    sptr<CleanCacheBufferInfoListener> cleanCacheListener = new CleanCacheBufferInfoListener(false);
    sptr<IBufferConsumerListener> listener = cleanCacheListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoCallCount_, 0);

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: OnCleanCacheForBufferInfoMapLocked
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call with nullptr listener
*                  2. call with listener not needing buffer info
*                  3. verify function returns early and no cache info is collected
*/
HWTEST_F(BufferQueueTest, OnCleanCacheForBufferInfoMapLocked001, TestSize.Level0)
{
    BufferQueue localBq("cleanCacheNoNeedInfoTest");

    localBq.bufferInfoMap_.push_back({});
    localBq.OnCleanCacheForBufferInfoMapLocked(nullptr);
    ASSERT_EQ(localBq.bufferInfoMap_.size(), 1u);

    sptr<CleanCacheNoNeedInfoListener> listener = new CleanCacheNoNeedInfoListener();
    localBq.OnCleanCacheForBufferInfoMapLocked(listener);
    ASSERT_EQ(localBq.bufferInfoMap_.size(), 1u);
    ASSERT_EQ(listener->cleanCacheForBufferInfoMapCount, 0u);
}

/*
* Function: CleanCacheBufferInfoMap003
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that needs buffer info
*                  2. Prepare acquired/non-acquired buffers in cache
*                  3. call CleanCache with cleanAll=true and check callback info
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap003, TestSize.Level0)
{
    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);

    sptr<CleanCacheBufferInfoListener> cleanCacheListener = new CleanCacheBufferInfoListener(true);
    sptr<IBufferConsumerListener> listener = cleanCacheListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    constexpr uint32_t seqFlushed = 100;
    constexpr uint32_t seqAcquired = 101;
    bq->bufferQueueCache_[seqFlushed].buffer = new SurfaceBufferImpl(seqFlushed);
    bq->bufferQueueCache_[seqFlushed].state = BUFFER_STATE_FLUSHED;
    bq->bufferQueueCache_[seqFlushed].fence = SyncFence::INVALID_FENCE;
    bq->bufferQueueCache_[seqAcquired].buffer = new SurfaceBufferImpl(seqAcquired);
    bq->bufferQueueCache_[seqAcquired].state = BUFFER_STATE_ACQUIRED;
    bq->bufferQueueCache_[seqAcquired].fence = SyncFence::INVALID_FENCE;

    ASSERT_EQ(bq->CleanCache(true, nullptr), GSERROR_OK);
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoCallCount_, 1);
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoSize_, 2u);
    ASSERT_EQ(cleanCacheListener->acquiredInfoCount_, 1);
    ASSERT_EQ(cleanCacheListener->nonAcquiredInfoCount_, 1);
    ASSERT_TRUE(bq->bufferInfoMap_.empty());

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanCacheBufferInfoMap004
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Unregister consumer listener and prefill bufferInfoMap_
*                  2. call CleanCache without listener
*                  3. check bufferInfoMap_ is cleared and no crash
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap004, TestSize.Level0)
{
    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_EQ(bq->UnregisterConsumerListener(), GSERROR_OK);

    bq->bufferInfoMap_.push_back({});
    bq->bufferInfoMap_.push_back({});
    ASSERT_EQ(bq->bufferInfoMap_.size(), 2u);

    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_TRUE(bq->bufferInfoMap_.empty());

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanCacheBufferInfoMap005
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that needs buffer info and prefill bufferInfoMap_ with empty cache
*                  2. call CleanCache
*                  3. check stale bufferInfoMap_ is cleared and callback is not called
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap005, TestSize.Level0)
{
    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);

    sptr<CleanCacheBufferInfoListener> cleanCacheListener = new CleanCacheBufferInfoListener(true);
    sptr<IBufferConsumerListener> listener = cleanCacheListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    bq->bufferInfoMap_.push_back({});
    ASSERT_EQ(bq->bufferInfoMap_.size(), 1u);

    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_TRUE(bq->bufferInfoMap_.empty());
    ASSERT_EQ(cleanCacheListener->cleanCacheInfoCallCount_, 0);

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanCacheBufferInfoMap006
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that reenters BufferQueue in OnCleanCacheForBufferInfoMap
*                  2. Prepare one flushed buffer in cache and call CleanCache
*                  3. check callback is invoked once outside the lock without deadlock
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap006, TestSize.Level0)
{
    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);

    sptr<CleanCacheReentrantListener> reentrantListener = new CleanCacheReentrantListener(bq.GetRefPtr());
    sptr<IBufferConsumerListener> listener = reentrantListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    constexpr uint32_t seqFlushed = 100;
    bq->bufferQueueCache_[seqFlushed].buffer = new SurfaceBufferImpl(seqFlushed);
    bq->bufferQueueCache_[seqFlushed].state = BUFFER_STATE_FLUSHED;
    bq->bufferQueueCache_[seqFlushed].fence = SyncFence::INVALID_FENCE;

    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);
    ASSERT_EQ(reentrantListener->cleanCacheInfoCallCount_, 1);
    ASSERT_EQ(reentrantListener->cleanCacheInfoSize_, 1u);
    ASSERT_EQ(reentrantListener->innerCleanCacheRet_, GSERROR_OK);
    ASSERT_EQ(reentrantListener->uniqueId_, bq->GetUniqueId());
    ASSERT_TRUE(bq->bufferInfoMap_.empty());

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanCacheBufferInfoMap007
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Register listener that needs buffer info and prepare three flushed buffers in cache
*                  2. call CleanCache concurrently from two threads
*                  3. check buffer infos are delivered exactly once in total
*/
HWTEST_F(BufferQueueTest, CleanCacheBufferInfoMap007, TestSize.Level0)
{
    ASSERT_EQ(bq->CleanCache(false, nullptr), GSERROR_OK);

    sptr<CleanCacheConcurrentListener> concurrentListener = new CleanCacheConcurrentListener();
    sptr<IBufferConsumerListener> listener = concurrentListener;
    ASSERT_EQ(bq->RegisterConsumerListener(listener), GSERROR_OK);

    constexpr uint32_t bufferCount = 3;
    for (uint32_t i = 0; i < bufferCount; i++) {
        uint32_t seq = 100 + i;
        bq->bufferQueueCache_[seq].buffer = new SurfaceBufferImpl(seq);
        bq->bufferQueueCache_[seq].state = BUFFER_STATE_FLUSHED;
        bq->bufferQueueCache_[seq].fence = SyncFence::INVALID_FENCE;
    }

    std::thread thread1([]() { bq->CleanCache(false, nullptr); });
    std::thread thread2([]() { bq->CleanCache(false, nullptr); });
    thread1.join();
    thread2.join();

    ASSERT_EQ(concurrentListener->cleanCacheInfoCallCount_.load(), 1);
    ASSERT_EQ(concurrentListener->totalInfoCount_.load(), bufferCount);
    ASSERT_TRUE(bq->bufferInfoMap_.empty());

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    ASSERT_EQ(bq->RegisterConsumerListener(defaultListener), GSERROR_OK);
}

/*
* Function: CleanProducerBySeqNum001
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. Prepare multiple producer buffers
*                  2. call CleanProducerBySeqNum with existing and non-existing seq
*                  3. check cache/list cleanup
*/
HWTEST_F(BufferQueueTest, CleanProducerBySeqNum001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE);

    IBufferProducer::RequestBufferReturnValue retval1;
    IBufferProducer::RequestBufferReturnValue retval2;
    sptr<BufferExtraData> bedata1 = new OHOS::BufferExtraDataImpl;
    sptr<BufferExtraData> bedata2 = new OHOS::BufferExtraDataImpl;
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;

    ASSERT_EQ(bq->RequestBuffer(requestConfig, bedata1, retval1), GSERROR_OK);
    ASSERT_EQ(bq->FlushBuffer(retval1.sequence, bedata1, acquireFence, flushConfig), GSERROR_OK);
    ASSERT_EQ(bq->RequestBuffer(requestConfig, bedata2, retval2), GSERROR_OK);
    ASSERT_EQ(bq->FlushBuffer(retval2.sequence, bedata2, acquireFence, flushConfig), GSERROR_OK);

    ASSERT_NE(bq->bufferQueueCache_.find(retval1.sequence), bq->bufferQueueCache_.end());
    ASSERT_NE(bq->bufferQueueCache_.find(retval2.sequence), bq->bufferQueueCache_.end());

    std::vector<uint32_t> seqNums = { retval1.sequence, 0xFFFFFFFF };
    bq->CleanProducerBySeqNum(seqNums);

    ASSERT_EQ(bq->bufferQueueCache_.find(retval1.sequence), bq->bufferQueueCache_.end());
    ASSERT_NE(bq->bufferQueueCache_.find(retval2.sequence), bq->bufferQueueCache_.end());

    bool inDirtyList = false;
    for (const auto seqNum : bq->dirtyList_) {
        if (seqNum == retval1.sequence) {
            inDirtyList = true;
            break;
        }
    }
    ASSERT_FALSE(inDirtyList);

    bq->CleanCache(false, nullptr);
}

/*
 * Function: CleanReleasedBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. call CleanReleasedBuffers when freeList is empty
 *                  2. check return value and cleanedSeqNums size
 */
HWTEST_F(BufferQueueTest, CleanReleasedBuffers001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    std::vector<uint32_t> cleanedSeqNums;
    GSError ret = bq->CleanReleasedBuffers(cleanedSeqNums);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(cleanedSeqNums.size(), 0u);
}

/*
 * Function: CleanReleasedBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush, acquire, release buffer
 *                  2. request, flush another buffer (set lastFlusedSequence_)
 *                  3. call CleanReleasedBuffers and check it skips lastFlusedSequence_
 */
HWTEST_F(BufferQueueTest, CleanReleasedBuffers002, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval1;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval1);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(retval1.buffer, nullptr);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval1.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer1;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    int64_t timestamp = 0;
    std::vector<Rect> damages;
    ret = bq->AcquireBuffer(buffer1, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->ReleaseBuffer(buffer1, releaseFence);
    ASSERT_EQ(ret, GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval2;
    ret = bq->RequestBuffer(requestConfig, bedata, retval2);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->FlushBuffer(retval2.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    uint32_t lastFlushedSeq = retval2.sequence;
    ASSERT_EQ(bq->lastFlusedSequence_, lastFlushedSeq);

    ASSERT_EQ(bq->freeList_.size(), 1u);

    std::vector<uint32_t> cleanedSeqNums;
    ret = bq->CleanReleasedBuffers(cleanedSeqNums);
    ASSERT_EQ(ret, GSERROR_OK);
    
    bool containsLastFlushed = false;
    for (auto seq : cleanedSeqNums) {
        if (seq == lastFlushedSeq) {
            containsLastFlushed = true;
            break;
        }
    }
    ASSERT_FALSE(containsLastFlushed);

    bool buffer1InCleaned = false;
    for (auto seq : cleanedSeqNums) {
        if (seq == buffer1->GetSeqNum()) {
            buffer1InCleaned = true;
            break;
        }
    }
    ASSERT_TRUE(buffer1InCleaned);
}

/*
 * Function: CleanReleasedBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush, acquire, release multiple buffers
 *                  2. call CleanReleasedBuffers
 *                  3. check all released buffers are cleaned
 */
HWTEST_F(BufferQueueTest, CleanReleasedBuffers003, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(5), GSERROR_OK);

    std::vector<uint32_t> releasedSeqs;
    for (int i = 0; i < 3; i++) {
        IBufferProducer::RequestBufferReturnValue retval;
        GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
        ASSERT_EQ(ret, GSERROR_OK);

        sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
        ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
        ASSERT_EQ(ret, GSERROR_OK);

        sptr<SurfaceBuffer> buffer;
        sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
        int64_t timestamp = 0;
        std::vector<Rect> damages;
        ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
        ASSERT_EQ(ret, GSERROR_OK);

        ret = bq->ReleaseBuffer(buffer, releaseFence);
        ASSERT_EQ(ret, GSERROR_OK);

        releasedSeqs.push_back(buffer->GetSeqNum());
    }

    ASSERT_EQ(bq->freeList_.size(), 3u);

    std::vector<uint32_t> cleanedSeqNums;
    GSError ret = bq->CleanReleasedBuffers(cleanedSeqNums);
    ASSERT_EQ(ret, GSERROR_OK);

    uint32_t lastFlushedSeq = bq->lastFlusedSequence_;
    size_t expectedCount = 0;
    for (auto seq : releasedSeqs) {
        if (seq != lastFlushedSeq) {
            expectedCount++;
        }
    }

    ASSERT_EQ(cleanedSeqNums.size(), expectedCount);

    for (auto releasedSeq : releasedSeqs) {
        if (releasedSeq == lastFlushedSeq) {
            continue;
        }
        bool found = false;
        for (auto cleanedSeq : cleanedSeqNums) {
            if (cleanedSeq == releasedSeq) {
                found = true;
                break;
            }
        }
        ASSERT_TRUE(found);
    }
}

/*
 * Function: CleanReleasedBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. register CleanCacheBufferInfoListener
 *                  2. request, flush, acquire, release buffer
 *                  3. call CleanReleasedBuffers
 *                  4. check listener is called
 */
HWTEST_F(BufferQueueTest, CleanReleasedBuffers004, TestSize.Level0)
{
    sptr<CleanCacheBufferInfoListener> listener = new CleanCacheBufferInfoListener(true);
    sptr<IBufferConsumerListener> listenerBase = listener;
    bq->RegisterConsumerListener(listenerBase);

    bq->CleanCache(false, nullptr);
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    int64_t timestamp = 0;
    std::vector<Rect> damages;
    ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->ReleaseBuffer(buffer, releaseFence);
    ASSERT_EQ(ret, GSERROR_OK);

    std::vector<uint32_t> cleanedSeqNums;
    ret = bq->CleanReleasedBuffers(cleanedSeqNums);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<IBufferConsumerListener> defaultListener = new BufferConsumerListener();
    bq->RegisterConsumerListener(defaultListener);
}

/**
 * Function: SetSingleBufferMode001
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 */
HWTEST_F(BufferQueueTest, SetSingleBufferMode001, TestSize.Level0)
{
    GSError ret = bq->SetSingleBufferMode(SingleBufferMode::SINGLE_BUFFER_MODE_TO_SINGLE);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(bq->singleBufferMode_, SingleBufferMode::SINGLE_BUFFER_MODE_TO_SINGLE);
}

/**
 * Function: GetAndResetSingleBufferMode001
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 */
HWTEST_F(BufferQueueTest, GetAndResetSingleBufferMode001, TestSize.Level0)
{
    bq->SetSingleBufferMode(SingleBufferMode::SINGLE_BUFFER_MODE_TO_SINGLE);
    SingleBufferMode mode = bq->GetAndResetSingleBufferMode();
    ASSERT_EQ(mode, SingleBufferMode::SINGLE_BUFFER_MODE_TO_SINGLE);
    ASSERT_EQ(bq->singleBufferMode_, SingleBufferMode::SINGLE_BUFFER_MODE_NONE);
}

/*
* Function: SetBufferName
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetBufferName with name length exceeds maximum (64)
*                  2. check ret is GSERROR_OUT_OF_RANGE
*                  3. call with boundary length (64) and check ret is GSERROR_OK
*/
HWTEST_F(BufferQueueTest, SetBufferNameTooLong001, TestSize.Level0)
{
    BufferQueue *bqTmp = new BufferQueue("testBufferNameInvalid");
    constexpr uint32_t maxLen = 64;
    std::string tooLongName(maxLen + 1, 'a');
    ASSERT_EQ(bqTmp->SetBufferName(tooLongName), OHOS::GSERROR_OUT_OF_RANGE);
    std::string validName(maxLen, 'a');
    ASSERT_EQ(bqTmp->SetBufferName(validName), OHOS::GSERROR_OK);
    bqTmp = nullptr;
}

/*
 * Function: DoFlushBufferLocked
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 */
HWTEST_F(BufferQueueTest, DoFlushBufferLocked001, TestSize.Level0)
{
    sptr<BufferQueue> bufferqueue = new BufferQueue("testBufferNameInvalid");
    uint32_t seq = 100;
    bufferqueue->bufferQueueCache_[seq].buffer = new SurfaceBufferImpl(seq);
    bufferqueue->bufferQueueCache_[seq].state = BUFFER_STATE_REQUESTED;
    bufferqueue->bufferQueueCache_[seq].config = { .usage = 0 };
    sptr<SyncFence> syncFence = SyncFence::INVALID_FENCE;
    bufferqueue->SetSingleBufferMode(SingleBufferMode::SINGLE_BUFFER_MODE_TO_SINGLE);
    auto ret = bufferqueue->DoFlushBuffer(seq, bedata, syncFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: SetScreenInfo and GetScreenInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call GetScreenInfo on a new BufferQueue and check default value
*                  2. call SetScreenInfo with valid rects and angle and check ret
*                  3. call GetScreenInfo and check the value
*/
HWTEST_F(BufferQueueTest, ScreenInfo001, TestSize.Level0)
{
    sptr<BufferQueue> bqTmp = new BufferQueue("testScreenInfo");
    Rect currentFrameRectGet = {1, 2, 3, 4};
    Rect originalRectGet = {5, 6, 7, 8};
    float angleGet = 1.0f;
    GSError ret = bqTmp->GetScreenInfo(currentFrameRectGet, originalRectGet, angleGet);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(currentFrameRectGet.x, 0);
    ASSERT_EQ(currentFrameRectGet.y, 0);
    ASSERT_EQ(currentFrameRectGet.w, 0);
    ASSERT_EQ(currentFrameRectGet.h, 0);
    ASSERT_EQ(originalRectGet.x, 0);
    ASSERT_EQ(originalRectGet.y, 0);
    ASSERT_EQ(originalRectGet.w, 0);
    ASSERT_EQ(originalRectGet.h, 0);
    ASSERT_EQ(angleGet, 0.0f);

    Rect currentFrameRectSet = { .x = 0x10, .y = 0x20, .w = 0x100, .h = 0x200 };
    Rect originalRectSet = { .x = 1, .y = 2, .w = 3, .h = 4 };
    ret = bqTmp->SetScreenInfo(currentFrameRectSet, originalRectSet, 90.0f);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bqTmp->GetScreenInfo(currentFrameRectGet, originalRectGet, angleGet);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(currentFrameRectGet.x, currentFrameRectSet.x);
    ASSERT_EQ(currentFrameRectGet.y, currentFrameRectSet.y);
    ASSERT_EQ(currentFrameRectGet.w, currentFrameRectSet.w);
    ASSERT_EQ(currentFrameRectGet.h, currentFrameRectSet.h);
    ASSERT_EQ(originalRectGet.x, originalRectSet.x);
    ASSERT_EQ(originalRectGet.y, originalRectSet.y);
    ASSERT_EQ(originalRectGet.w, originalRectSet.w);
    ASSERT_EQ(originalRectGet.h, originalRectSet.h);
    ASSERT_EQ(angleGet, 90.0f);
}

/*
* Function: SetScreenInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetScreenInfo with negative w/h and check ret
*                  2. call SetScreenInfo with out-of-range angle and check the ret
*                  3. call GetScreenInfo and check the stored screen info
*/
HWTEST_F(BufferQueueTest, ScreenInfo002, TestSize.Level0)
{
    Rect currentFrameRectSet = { .x = 1, .y = 2, .w = 3, .h = 4 };
    Rect originalRectSet = { .x = 5, .y = 6, .w = 7, .h = 8 };
    GSError ret = bq->SetScreenInfo(currentFrameRectSet, originalRectSet, 45.0f);
    ASSERT_EQ(ret, GSERROR_OK);

    Rect invalidRect = { .x = 0, .y = 0, .w = -1, .h = 4 };
    ret = bq->SetScreenInfo(invalidRect, originalRectSet, 45.0f);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);

    invalidRect = { .x = 0, .y = 0, .w = 4, .h = -1 };
    ret = bq->SetScreenInfo(currentFrameRectSet, invalidRect, 45.0f);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);

    ret = bq->SetScreenInfo(currentFrameRectSet, originalRectSet, -0.1f);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->SetScreenInfo(currentFrameRectSet, originalRectSet, 360.1f);
    ASSERT_EQ(ret, GSERROR_OK);

    Rect currentFrameRectGet = {0, 0, 0, 0};
    Rect originalRectGet = {0, 0, 0, 0};
    float angleGet = 0.0f;
    ret = bq->GetScreenInfo(currentFrameRectGet, originalRectGet, angleGet);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(currentFrameRectGet.x, currentFrameRectSet.x);
    ASSERT_EQ(currentFrameRectGet.y, currentFrameRectSet.y);
    ASSERT_EQ(currentFrameRectGet.w, currentFrameRectSet.w);
    ASSERT_EQ(currentFrameRectGet.h, currentFrameRectSet.h);
    ASSERT_EQ(originalRectGet.x, originalRectSet.x);
    ASSERT_EQ(originalRectGet.y, originalRectSet.y);
    ASSERT_EQ(originalRectGet.w, originalRectSet.w);
    ASSERT_EQ(originalRectGet.h, originalRectSet.h);
    ASSERT_EQ(angleGet, 360.1f);
}

static GSError RequestAndFlushWithScreenInfo(const sptr<BufferQueue> &queue, const Rect &currentFrameRect,
    const Rect &originalRect, float angle)
{
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = queue->RequestBuffer(BufferQueueTest::requestConfig, BufferQueueTest::bedata, retval);
    EXPECT_EQ(ret, GSERROR_OK);
    if (ret != GSERROR_OK) {
        return ret;
    }
    EXPECT_NE(retval.buffer, nullptr);
    ret = queue->SetScreenInfo(currentFrameRect, originalRect, angle);
    EXPECT_EQ(ret, GSERROR_OK);
    if (ret != GSERROR_OK) {
        return ret;
    }
    return queue->FlushBuffer(retval.sequence, BufferQueueTest::bedata, SyncFence::INVALID_FENCE,
        BufferQueueTest::flushConfig);
}

static GSError AcquireAndCheckScreenInfo(const sptr<BufferQueue> &queue, const Rect &expectedCurrentFrameRect,
    const Rect &expectedOriginalRect, float expectedAngle)
{
    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    int64_t timestamp = 0;
    std::vector<Rect> damages;
    GSError ret = queue->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    EXPECT_EQ(ret, GSERROR_OK);
    if (ret != GSERROR_OK) {
        return ret;
    }
    Rect currentFrameRectGet = {0, 0, 0, 0};
    Rect originalRectGet = {0, 0, 0, 0};
    float angleGet = 0.0f;
    buffer->GetSurfaceBufferScreenInfo(currentFrameRectGet, originalRectGet, angleGet);
    EXPECT_EQ(currentFrameRectGet.x, expectedCurrentFrameRect.x);
    EXPECT_EQ(currentFrameRectGet.y, expectedCurrentFrameRect.y);
    EXPECT_EQ(currentFrameRectGet.w, expectedCurrentFrameRect.w);
    EXPECT_EQ(currentFrameRectGet.h, expectedCurrentFrameRect.h);
    EXPECT_EQ(originalRectGet.x, expectedOriginalRect.x);
    EXPECT_EQ(originalRectGet.y, expectedOriginalRect.y);
    EXPECT_EQ(originalRectGet.w, expectedOriginalRect.w);
    EXPECT_EQ(originalRectGet.h, expectedOriginalRect.h);
    EXPECT_EQ(angleGet, expectedAngle);
    return queue->ReleaseBuffer(buffer, releaseFence);
}

/*
* Function: SetScreenInfo with FlushBuffer and AcquireBuffer
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. request two buffers
*                  2. set screen info A, flush the first buffer, then set screen info B, flush the second buffer
*                  3. acquire buffers and check each acquired buffer carries the screen info set before its own flush
*/
HWTEST_F(BufferQueueTest, ScreenInfo003, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    Rect currentFrameRectA = { .x = 0x10, .y = 0x20, .w = 0x100, .h = 0x200 };
    Rect originalRectA = { .x = 1, .y = 2, .w = 3, .h = 4 };
    Rect currentFrameRectB = { .x = 0x30, .y = 0x40, .w = 0x300, .h = 0x400 };
    Rect originalRectB = { .x = 5, .y = 6, .w = 7, .h = 8 };

    GSError ret = RequestAndFlushWithScreenInfo(bq, currentFrameRectA, originalRectA, 45.0f);
    ASSERT_EQ(ret, GSERROR_OK);
    ret = RequestAndFlushWithScreenInfo(bq, currentFrameRectB, originalRectB, 90.0f);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = AcquireAndCheckScreenInfo(bq, currentFrameRectA, originalRectA, 45.0f);
    ASSERT_EQ(ret, GSERROR_OK);
    ret = AcquireAndCheckScreenInfo(bq, currentFrameRectB, originalRectB, 90.0f);
    ASSERT_EQ(ret, GSERROR_OK);
}

// ------------------------- wait listener (fix ipc full) -------------------------
namespace {
class WaitNotifyCountingListener : public ProducerListenerStub {
public:
    WaitNotifyCountingListener() = default;
    ~WaitNotifyCountingListener() override = default;
    GSError OnBufferReleased() override { return GSERROR_NOT_SUPPORT; }
    GSError OnBufferReleasedWithFence(const sptr<SurfaceBuffer>& buffer, const sptr<SyncFence>& fence) override
    {
        return GSERROR_NOT_SUPPORT;
    }
    GSError OnPropertyChange(const SurfaceProperty& property) override { return GSERROR_NOT_SUPPORT; }
    GSError OnRequestBufferNotify() override
    {
        callCount++;
        return GSERROR_OK;
    }
    void ResetReleaseFunc() override {}
    std::atomic<int32_t> callCount { 0 };
};

// Fails the first failCount calls, succeeds the next successCount calls, then fails forever.
class WaitNotifyFlakyListener : public ProducerListenerStub {
public:
    explicit WaitNotifyFlakyListener(int32_t failCount, int32_t successCount = 0)
        : failCount_(failCount), successCount_(successCount) {}
    ~WaitNotifyFlakyListener() override = default;
    GSError OnBufferReleased() override { return GSERROR_NOT_SUPPORT; }
    GSError OnBufferReleasedWithFence(const sptr<SurfaceBuffer>& buffer, const sptr<SyncFence>& fence) override
    {
        return GSERROR_NOT_SUPPORT;
    }
    GSError OnPropertyChange(const SurfaceProperty& property) override { return GSERROR_NOT_SUPPORT; }
    GSError OnRequestBufferNotify() override
    {
        callCount++;
        int32_t index = callIndex_++;
        if (index < failCount_) {
            return GSERROR_BINDER;
        }
        if (index < failCount_ + successCount_) {
            return GSERROR_OK;
        }
        return GSERROR_BINDER;
    }
    void ResetReleaseFunc() override {}
    std::atomic<int32_t> callCount { 0 };
private:
    std::atomic<int32_t> callIndex_ { 0 };
    int32_t failCount_;
    int32_t successCount_;
};
} // namespace

// Constants below must be kept in sync with the wait-notify constants in
// surface/src/buffer_queue.cpp (they are not exported for tests).
constexpr int32_t TEST_WAIT_LISTENER_PID = 9999;
constexpr int32_t TEST_WAIT_LISTENER_OTHER_PID = 10000;
constexpr int32_t TEST_WAIT_LISTENER_CAP = 8; // MAX_WAIT_LISTENER_COUNT
constexpr int32_t TEST_WAIT_NOTIFY_FAIL_LIMIT = 16; // MAX_WAIT_NOTIFY_FAIL_COUNT
constexpr uint32_t TEST_WAIT_NOTIFY_MARK_CAP = 128; // MAX_WAIT_NOTIFY_COUNT
constexpr int32_t TEST_WAIT_NOTIFY_MARK_ROUNDS = 200; // more marks than the cap
constexpr uint32_t TEST_WAIT_NOTIFY_QUEUE_SIZE = 1; // single-buffer queue for full-queue cases
constexpr uint32_t TEST_WAIT_NOTIFY_GROWN_QUEUE_SIZE = 2; // grown size freeing one slot
constexpr int32_t TEST_NOTIFY_COUNT_ONCE = 1;
constexpr int32_t TEST_NOTIFY_COUNT_AFTER_SECOND = 2;
constexpr int32_t TEST_NOTIFY_COUNT_AFTER_THIRD = 3;

static sptr<BufferQueue> CreateWaitNotifyQueue(const std::string &name)
{
    sptr<BufferQueue> localBq = new BufferQueue(name);
    sptr<IBufferConsumerListener> consumerListener = new BufferConsumerListener();
    localBq->RegisterConsumerListener(consumerListener);
    localBq->SetQueueSize(TEST_WAIT_NOTIFY_QUEUE_SIZE);
    return localBq;
}

// Occupy the only buffer of a size-1 queue, then trigger one NO_BUFFER mark.
static GSError OccupyAndMarkOnce(sptr<BufferQueue> &localBq,
    struct IBufferProducer::RequestBufferReturnValue &retval)
{
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    GSError ret = localBq->RequestBuffer(BufferQueueTest::requestConfig, bedata, retval);
    if (ret != GSERROR_OK) {
        return ret;
    }
    struct IBufferProducer::RequestBufferReturnValue markRetval;
    ret = localBq->RequestBuffer(BufferQueueTest::requestConfig, bedata, markRetval, true);
    if (ret != GSERROR_NO_BUFFER) {
        return ret == GSERROR_OK ? GSERROR_INTERNAL : ret;
    }
    return GSERROR_OK;
}

/*
* Function: RegisterWaitListener
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call RegisterWaitListener with nullptr and check ret
*                  2. call RegisterWaitListener with a valid listener and check ret
*/
HWTEST_F(BufferQueueTest, RegisterWaitListener001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyParam");
    ASSERT_EQ(localBq->RegisterWaitListener(nullptr, TEST_WAIT_LISTENER_PID), GSERROR_INVALID_ARGUMENTS);
    sptr<IProducerListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    localBq = nullptr;
}

/*
* Function: Wait notify mark and consume
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register a wait listener, accumulate marks by repeated NO_BUFFER requests
*                  2. each cancel consumes one mark and sends one notify
*                  3. no notify after all marks are consumed
*/
HWTEST_F(BufferQueueTest, WaitNotifyMarkConsume001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyMark");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    // Two more NO_BUFFER requests accumulate two extra marks.
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    struct IBufferProducer::RequestBufferReturnValue markRetval;
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, markRetval, true), GSERROR_NO_BUFFER);
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, markRetval, true), GSERROR_NO_BUFFER);
    // 3 marks in total.

    // First cancel consumes one mark and notifies once.
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    // Re-occupy the free slot with a successful request (no new mark) and cancel again:
    // the second and third cancels consume the remaining two marks.
    struct IBufferProducer::RequestBufferReturnValue retval2;
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, retval2), GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(retval2.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_AFTER_SECOND);
    struct IBufferProducer::RequestBufferReturnValue retval3;
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, retval3), GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(retval3.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_AFTER_THIRD);

    // All marks consumed: cancel without a pending mark must not notify.
    GSError ret = localBq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_AFTER_THIRD);
    localBq = nullptr;
}

/*
* Function: Wait notify consecutive-failure cleanup
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register a listener whose OnRequestBufferNotify always fails
*                  2. each mark-then-cancel round fails one notify and grows the counter
*                  3. after 16 consecutive failures the listener is cleared and no more notify
*/
HWTEST_F(BufferQueueTest, WaitNotifyConsecutiveFail001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyFail");
    constexpr int32_t flakyAlwaysFailCount = TEST_WAIT_NOTIFY_FAIL_LIMIT + 1; // never reaches success phase
    sptr<WaitNotifyFlakyListener> listener = new WaitNotifyFlakyListener(flakyAlwaysFailCount);
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    for (int32_t i = 0; i < TEST_WAIT_NOTIFY_FAIL_LIMIT; i++) {
        ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
        ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    }
    EXPECT_EQ(listener->callCount.load(), TEST_WAIT_NOTIFY_FAIL_LIMIT);

    // Listener cleared after 16 consecutive failures: mark-then-cancel sends no notify.
    struct IBufferProducer::RequestBufferReturnValue markRetval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, markRetval), GSERROR_NO_BUFFER);
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_WAIT_NOTIFY_FAIL_LIMIT);
    localBq = nullptr;
}

/*
* Function: Wait notify failure counter reset on success
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register a listener failing the first 2 calls then succeeding
*                  2. a success resets the consecutive-failure counter to 0
*                  3. 2 failures + 1 success + 16 consecutive failures reaches the threshold
*                     at the 19th call, and the chain is cleared afterwards
*/
HWTEST_F(BufferQueueTest, WaitNotifyFailResetOnSuccess001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyReset");
    constexpr int32_t initialFailCount = 2;
    constexpr int32_t initialSuccessCount = 1;
    constexpr int32_t totalCalls = initialFailCount + initialSuccessCount + TEST_WAIT_NOTIFY_FAIL_LIMIT;
    // Fails the first 2 calls, succeeds the 3rd, then fails forever: only 16 consecutive
    // failures after the success can reach the cleanup threshold.
    sptr<WaitNotifyFlakyListener> listener = new WaitNotifyFlakyListener(initialFailCount, initialSuccessCount);
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    for (int32_t i = 0; i < totalCalls; i++) {
        ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
        ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    }
    EXPECT_EQ(listener->callCount.load(), totalCalls);

    // Without 16 consecutive failures the listener survived until the last call; now cleared.
    struct IBufferProducer::RequestBufferReturnValue markRetval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, markRetval), GSERROR_NO_BUFFER);
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), totalCalls);
    localBq = nullptr;
}

/*
 * Function: CleanReleasedBuffers
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush, acquire, release buffer
 *                  2. call AcquireLastFlushedBuffer to record acquireLastFlushedBufSequence_
 *                  3. call CleanReleasedBuffers and check acquireLastFlushedBufSequence_ is reset
 *                  4. call ReleaseLastFlushedBuffer and check it fails because sequence is invalid
 */
HWTEST_F(BufferQueueTest, CleanReleasedBuffers005, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    bq->acquireLastFlushedBufSequence_ = 0xFFFFFFFFu;
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    int64_t timestamp = 0;
    std::vector<Rect> damages;
    ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->ReleaseBuffer(buffer, releaseFence);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> lastFlushedBuffer;
    sptr<SyncFence> lastFlushedFence;
    float matrix[16] = {};
    ret = bq->AcquireLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(bq->acquireLastFlushedBufSequence_, sequence);

    std::vector<uint32_t> cleanedSeqNums;
    ret = bq->CleanReleasedBuffers(cleanedSeqNums);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(cleanedSeqNums.size(), 1u);
    ASSERT_EQ(cleanedSeqNums[0], sequence);
    ASSERT_EQ(bq->acquireLastFlushedBufSequence_, 0xFFFFFFFFu);
    ASSERT_EQ(bq->ReleaseLastFlushedBuffer(sequence), SURFACE_ERROR_BUFFER_STATE_INVALID);
}

/*
* Function: Wait notify mark upper bound
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register a wait listener
*                  2. accumulate 200 NO_BUFFER marks on a full queue
*                  3. waitNotifyCount_ is capped at 128 (MAX_WAIT_NOTIFY_COUNT)
*/
HWTEST_F(BufferQueueTest, WaitNotifyMarkUpperBound001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyBound");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    struct IBufferProducer::RequestBufferReturnValue markRetval;
    for (int32_t i = 0; i < TEST_WAIT_NOTIFY_MARK_ROUNDS; i++) {
        ASSERT_EQ(localBq->RequestBuffer(requestConfig, bedata, markRetval, true), GSERROR_NO_BUFFER);
    }
    EXPECT_EQ(localBq->waitNotifyCount_, TEST_WAIT_NOTIFY_MARK_CAP); // 201 marks requested, capped at 128

    // No notify is sent before any consume path runs.
    EXPECT_EQ(listener->callCount.load(), 0);
    localBq = nullptr;
}

static void TriggerWaitNotifyOnce(const std::string &name,
    const std::function<GSError(sptr<BufferQueue> &)> &trigger)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue(name);
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    ASSERT_EQ(trigger(localBq), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    localBq = nullptr;
}

static void TriggerWaitNotifyOnCleanReleasedBuffers()
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyReleased");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, nullptr), GSERROR_OK); // mark consumed: count=1
    // Accumulate a new mark, then release the slot back to the free list.
    struct IBufferProducer::RequestBufferReturnValue occupyRetval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, occupyRetval), GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(occupyRetval.sequence, nullptr), GSERROR_OK); // count=2
    std::vector<uint32_t> cleanedSeqNums;
    ASSERT_EQ(localBq->CleanReleasedBuffers(cleanedSeqNums), GSERROR_OK);
    // notify count after two cancels: each cancel consumed one mark and notified once
    constexpr int32_t notifyCountAfterCancels = 2;
    EXPECT_EQ(listener->callCount.load(), notifyCountAfterCancels);
    localBq = nullptr;
}

static void TriggerWaitNotifyOnReleaseLastFlushedBuffer()
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyLastFlush");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    sptr<SyncFence> flushFence = SyncFence::INVALID_FENCE;
    BufferFlushConfigWithDamages flushDamages = {};
    ASSERT_EQ(localBq->FlushBuffer(retval.sequence, bedata, flushFence, flushDamages), GSERROR_OK);
    sptr<SurfaceBuffer> lastFlushedBuffer = nullptr;
    sptr<SyncFence> lastFlushedFence = SyncFence::INVALID_FENCE;
    // element count of a 4x4 transform matrix
    constexpr int32_t matrixSize = 16;
    float matrix[matrixSize] = { 0.0f };
    ASSERT_EQ(localBq->AcquireLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, matrixSize, false),
        GSERROR_OK);
    ASSERT_EQ(localBq->ReleaseLastFlushedBuffer(lastFlushedBuffer->GetSeqNum()), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    localBq = nullptr;
}

/*
* Function: Wait notify trigger points
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register a wait listener and reserve one mark on a full queue
*                  2. trigger each buffer-available path (GoBackground / CleanCache /
*                     OnConsumerDied / SetStatus / CleanReleasedBuffers / SetQueueSize /
*                     ReleaseLastFlushedBuffer) and check the mark is consumed and notified
*/
HWTEST_F(BufferQueueTest, WaitNotifyTriggerPoints001, TestSize.Level0)
{
    TriggerWaitNotifyOnce("waitNotifyGoBg", [](sptr<BufferQueue> &localBq) {
        return localBq->GoBackground();
    });
    TriggerWaitNotifyOnce("waitNotifyClean", [](sptr<BufferQueue> &localBq) {
        return localBq->CleanCache(true, nullptr);
    });
    TriggerWaitNotifyOnce("waitNotifyDied", [](sptr<BufferQueue> &localBq) {
        return localBq->OnConsumerDied();
    });
    TriggerWaitNotifyOnce("waitNotifyStatus", [](sptr<BufferQueue> &localBq) {
        localBq->SetStatus(false);
        return GSERROR_OK;
    });
    TriggerWaitNotifyOnCleanReleasedBuffers();
    TriggerWaitNotifyOnce("waitNotifyGrow", [](sptr<BufferQueue> &localBq) {
        // used size(1) < new size(2): a slot is free
        return localBq->SetQueueSize(TEST_WAIT_NOTIFY_GROWN_QUEUE_SIZE);
    });
    TriggerWaitNotifyOnReleaseLastFlushedBuffer();
}

/*
* Function: Wait notify multi-listener fanout
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register two wait listeners from the same pid
*                  2. reserve one mark on a full queue, then cancel
*                  3. both listeners are notified once
*/
HWTEST_F(BufferQueueTest, WaitNotifyMultiListenerFanout001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyFanout");
    sptr<WaitNotifyCountingListener> listener1 = new WaitNotifyCountingListener();
    sptr<WaitNotifyCountingListener> listener2 = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener1, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    ASSERT_EQ(localBq->RegisterWaitListener(listener2, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener1->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    EXPECT_EQ(listener2->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    localBq = nullptr;
}

/*
* Function: Wait notify listener dedup on re-register
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register the same listener object twice
*                  2. reserve one mark, then cancel
*                  3. the listener is notified only once (no duplicate entry)
*/
HWTEST_F(BufferQueueTest, WaitNotifyListenerDedup001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyDedup");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    localBq = nullptr;
}

/*
* Function: Wait notify listener LRU eviction
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register MAX_WAIT_LISTENER_COUNT + 1 listeners
*                  2. the oldest listener is evicted on the overflowing registration
*                  3. after one mark + cancel the evicted listener gets no notify,
*                     the others get one each
*/
HWTEST_F(BufferQueueTest, WaitNotifyListenerLruEvict001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyLru");
    sptr<WaitNotifyCountingListener> evicted = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(evicted, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    std::vector<sptr<WaitNotifyCountingListener>> survivors;
    // 1 + cap(8) registrations: the first one is evicted on the overflowing registration
    constexpr int32_t survivorCount = TEST_WAIT_LISTENER_CAP;
    for (int32_t i = 0; i < survivorCount; i++) {
        sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
        ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
        survivors.emplace_back(listener);
    }

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(evicted->callCount.load(), 0);
    for (auto &listener : survivors) {
        EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    }
    localBq = nullptr;
}

/*
* Function: Wait notify prune by pid
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. register two listeners with different pids
*                  2. prune listeners except the kept pid
*                  3. after one mark + cancel only the kept listener is notified
*/
HWTEST_F(BufferQueueTest, WaitNotifyPruneByPid001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyPrune");
    sptr<WaitNotifyCountingListener> keptListener = new WaitNotifyCountingListener();
    sptr<WaitNotifyCountingListener> staleListener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(keptListener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    ASSERT_EQ(localBq->RegisterWaitListener(staleListener, TEST_WAIT_LISTENER_OTHER_PID), GSERROR_OK);
    ASSERT_EQ(localBq->PruneWaitListenersExceptPid(TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(keptListener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    EXPECT_EQ(staleListener->callCount.load(), 0);
    localBq = nullptr;
}

/*
* Function: Wait notify clear listeners
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. reserve one mark, then clear all listeners
*                  2. the pending mark is dropped: cancel sends no notify
*                  3. re-register and repeat mark + cancel: exactly one notify
*/
HWTEST_F(BufferQueueTest, WaitNotifyClearListeners001, TestSize.Level0)
{
    sptr<BufferQueue> localBq = CreateWaitNotifyQueue("waitNotifyClear");
    sptr<WaitNotifyCountingListener> listener = new WaitNotifyCountingListener();
    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);

    struct IBufferProducer::RequestBufferReturnValue retval;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval), GSERROR_OK);
    ASSERT_EQ(localBq->ClearWaitListeners(), GSERROR_OK);
    EXPECT_EQ(localBq->waitNotifyCount_, 0u);
    sptr<BufferExtraData> bedata = new BufferExtraDataImpl;
    ASSERT_EQ(localBq->CancelBuffer(retval.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), 0);

    ASSERT_EQ(localBq->RegisterWaitListener(listener, TEST_WAIT_LISTENER_PID), GSERROR_OK);
    struct IBufferProducer::RequestBufferReturnValue retval2;
    ASSERT_EQ(OccupyAndMarkOnce(localBq, retval2), GSERROR_OK);
    ASSERT_EQ(localBq->CancelBuffer(retval2.sequence, bedata), GSERROR_OK);
    EXPECT_EQ(listener->callCount.load(), TEST_NOTIFY_COUNT_ONCE);
    localBq = nullptr;
}

/*
* Function: AcquireBufferForTunnel
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. request and flush buffer
*                  2. call AcquireBufferForTunnel with non-positive expectPresentTimestamp
*                  3. check ret and buffer
*/
HWTEST_F(BufferQueueTest, AcquireBufferForTunnel001, TestSize.Level0)
{
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    IConsumerSurface::AcquireBufferReturnValue returnValue;
    ret = bq->AcquireBufferForTunnel(returnValue, 0, false);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(returnValue.buffer, nullptr);
    ASSERT_EQ(returnValue.buffer->GetSeqNum(), sequence);

    ret = bq->ReleaseBuffer(returnValue.buffer, returnValue.fence);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: AcquireBufferForTunnel
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. request and flush buffer with explicit desiredPresentTimestamp
*                  2. call AcquireBufferForTunnel with positive expectPresentTimestamp
*                  3. check ret and buffer
*/
HWTEST_F(BufferQueueTest, AcquireBufferForTunnel002, TestSize.Level0)
{
    static const int64_t oneSecondNs = 1000000000;

    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;

    BufferFlushConfigWithDamages tunnelFlushConfig = flushConfig;
    tunnelFlushConfig.desiredPresentTimestamp = now;
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, tunnelFlushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    IConsumerSurface::AcquireBufferReturnValue returnValue;
    ret = bq->AcquireBufferForTunnel(returnValue, now + oneSecondNs, false);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(returnValue.buffer, nullptr);
    ASSERT_EQ(returnValue.buffer->GetSeqNum(), sequence);

    ret = bq->ReleaseBuffer(returnValue.buffer, returnValue.fence);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: FlushBuffer tunnel pendingBufferNum
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. set game tunnel layer info
*                  2. request and flush one buffer, then acquire it
*                  3. request and flush another buffer after acquire
*                  4. check pending dirtyList size and FlushBuffer ret
*/
HWTEST_F(BufferQueueTest, FlushBufferTunnelPendingBufferNum001, TestSize.Level0)
{
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);

    TunnelLayerInfo info;
    info.tunnelTypeMask = TunnelTypeMask::TUNNEL_TYPE_GAME;
    GSError ret = bq->SetTunnelLayerInfo(info);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(bq->tunnelLayerState_.tunnelLayerId, 0u);

    IBufferProducer::RequestBufferReturnValue retval;
    ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(retval.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> fence = SyncFence::INVALID_FENCE;
    ret = bq->AcquireBuffer(buffer, fence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval2;
    ret = bq->RequestBuffer(requestConfig, bedata, retval2);
    ASSERT_EQ(ret, GSERROR_OK);

    ret = bq->FlushBuffer(retval2.sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(bq->dirtyList_.size(), 1u);

    IConsumerSurface::AcquireBufferReturnValue returnValue;
    ret = bq->AcquireBufferForTunnel(returnValue, 0, false);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(returnValue.buffer, nullptr);
    ASSERT_EQ(returnValue.buffer->GetSeqNum(), retval2.sequence);

    ret = bq->ReleaseBuffer(buffer, fence);
    ASSERT_EQ(ret, GSERROR_OK);
    ret = bq->ReleaseBuffer(returnValue.buffer, returnValue.fence);
    ASSERT_EQ(ret, GSERROR_OK);
}

/*
* Function: SetTunnelLayerInfo and GetTunnelLayerInfo
* Type: Function
* Rank: Important(2)
* EnvConditions: N/A
* CaseDescription: 1. call SetTunnelLayerInfo with TUNNEL_TYPE_GAME
*                  2. call GetTunnelLayerInfo and check tunnelLayerId and property
*/
HWTEST_F(BufferQueueTest, TunnelLayerInfo001, TestSize.Level0)
{
    TunnelLayerInfo info;
    info.tunnelTypeMask = TunnelTypeMask::TUNNEL_TYPE_GAME;
    GSError ret = bq->SetTunnelLayerInfo(info);
    ASSERT_EQ(ret, GSERROR_OK);

    TunnelLayerState state;
    ret = bq->GetTunnelLayerInfo(state);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(state.tunnelLayerInfo.tunnelTypeMask, TunnelTypeMask::TUNNEL_TYPE_GAME);
    ASSERT_EQ(state.tunnelLayerId, bq->GetUniqueId());
    ASSERT_EQ(state.property, static_cast<TunnelLayerProperty>(
        TUNNEL_PROP_BUFFER_ADDR | TUNNEL_PROP_WITH_RELEASE_FENCE));
}

/*
 * Function: GetLastFlushedBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. create a BufferQueue and check lastFlusedSequence_ is INVALID_SEQUENCE
 *                  2. call GetLastFlushedBuffer and AcquireLastFlushedBuffer
 *                  3. check ret is SURFACE_ERROR_UNKOWN and no buffer or fence is returned
 */
HWTEST_F(BufferQueueTest, GetLastFlushedBuffer001, TestSize.Level0)
{
    constexpr uint32_t invalidSequence = 0xFFFFFFFFu;
    sptr<BufferQueue> tmpBq = new BufferQueue("test");
    ASSERT_EQ(tmpBq->lastFlusedSequence_, invalidSequence);
 
    sptr<SurfaceBuffer> lastFlushedBuffer;
    sptr<SyncFence> lastFlushedFence;
    float matrix[16] = {};
    ASSERT_EQ(tmpBq->GetLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false),
        SURFACE_ERROR_UNKOWN);
    ASSERT_EQ(lastFlushedBuffer, nullptr);
    ASSERT_EQ(lastFlushedFence, nullptr);
 
    ASSERT_EQ(tmpBq->AcquireLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false),
        SURFACE_ERROR_UNKOWN);
    ASSERT_EQ(lastFlushedBuffer, nullptr);
    ASSERT_EQ(lastFlushedFence, nullptr);
    ASSERT_EQ(tmpBq->acquireLastFlushedBufSequence_, invalidSequence);
}
 
/*
 * Function: GetLastFlushedBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush, acquire, release buffer
 *                  2. call GetLastFlushedBuffer and check ret
 *                  3. call CleanReleasedBuffers and check lastFlusedSequence_ is reset to INVALID_SEQUENCE
 *                  4. call GetLastFlushedBuffer and AcquireLastFlushedBuffer, check ret is SURFACE_ERROR_UNKOWN
 */
HWTEST_F(BufferQueueTest, GetLastFlushedBuffer002, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    bq->acquireLastFlushedBufSequence_ = 0xFFFFFFFFu;
    ASSERT_EQ(bq->SetQueueSize(3), GSERROR_OK);
 
    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;
 
    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(bq->lastFlusedSequence_, sequence);
 
    sptr<SurfaceBuffer> lastFlushedBuffer;
    sptr<SyncFence> lastFlushedFence;
    float matrix[16] = {};
    ret = bq->GetLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(lastFlushedBuffer, nullptr);
    ASSERT_EQ(lastFlushedBuffer->GetSeqNum(), sequence);
    ASSERT_EQ(lastFlushedFence, acquireFence);
 
    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    int64_t timestamp = 0;
    std::vector<Rect> damages;
    ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_EQ(bq->ReleaseBuffer(buffer, releaseFence), GSERROR_OK);
 
    std::vector<uint32_t> cleanedSeqNums;
    ASSERT_EQ(bq->CleanReleasedBuffers(cleanedSeqNums), GSERROR_OK);
    ASSERT_EQ(bq->lastFlusedSequence_, 0xFFFFFFFFu);
 
    lastFlushedBuffer = nullptr;
    lastFlushedFence = nullptr;
    ASSERT_EQ(bq->GetLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false),
        SURFACE_ERROR_UNKOWN);
    ASSERT_EQ(lastFlushedBuffer, nullptr);
    ASSERT_EQ(lastFlushedFence, nullptr);
    ASSERT_EQ(bq->AcquireLastFlushedBuffer(lastFlushedBuffer, lastFlushedFence, matrix, 16, false),
        SURFACE_ERROR_UNKOWN);
    ASSERT_EQ(bq->acquireLastFlushedBufSequence_, 0xFFFFFFFFu);
}
 
/*
 * Function: AttachBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. construct a SurfaceBuffer whose sequence is INVALID_SEQUENCE
 *                  2. call AttachBuffer and check ret is GSERROR_INVALID_ARGUMENTS
 *                  3. check that the buffer is not added to bufferQueueCache_
 */
HWTEST_F(BufferQueueTest, AttachBufferInvalidSequence001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    uint32_t usedSizeBefore = bq->GetUsedSize();
    sptr<SurfaceBuffer> buffer = new SurfaceBufferImpl(0xFFFFFFFFu);
    ASSERT_NE(buffer, nullptr);
    ASSERT_EQ(buffer->GetSeqNum(), 0xFFFFFFFFu);
    int32_t timeOut = 0;
 
    GSError ret = bq->AttachBuffer(buffer, timeOut);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ(bq->GetUsedSize(), usedSizeBefore);
    ASSERT_EQ(bq->bufferQueueCache_.count(0xFFFFFFFFu), 0u);
}
 
/*
 * Function: AttachBufferToQueue
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. construct a SurfaceBuffer whose sequence is INVALID_SEQUENCE
 *                  2. call AttachBufferToQueue with PRODUCER_INVOKER and check ret is GSERROR_INVALID_ARGUMENTS
 *                  3. check that the buffer is not added to bufferQueueCache_
 */
HWTEST_F(BufferQueueTest, AttachBufferToQueueInvalidSequence001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);
    uint32_t usedSizeBefore = bq->GetUsedSize();
    sptr<SurfaceBuffer> buffer = new SurfaceBufferImpl(0xFFFFFFFFu);
    ASSERT_NE(buffer, nullptr);
    ASSERT_EQ(buffer->GetSeqNum(), 0xFFFFFFFFu);
 
    GSError ret = bq->AttachBufferToQueue(buffer, InvokerType::PRODUCER_INVOKER);
    ASSERT_EQ(ret, GSERROR_INVALID_ARGUMENTS);
    ASSERT_EQ(bq->GetUsedSize(), usedSizeBefore);
    ASSERT_EQ(bq->bufferQueueCache_.count(0xFFFFFFFFu), 0u);
}

/*
 * Function: ReleaseBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush and acquire buffer
 *                  2. call ReleaseBuffer with a null fence while the buffer sync fence is null
 *                  3. check ret is GSERROR_OK and the fence in cache falls back to an invalid fence
 */
HWTEST_F(BufferQueueTest, ReleaseBufferNullFence001, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(buffer, nullptr);
    ASSERT_EQ(buffer->GetSeqNum(), sequence);
    ASSERT_EQ(buffer->GetSyncFence(), nullptr);

    sptr<SyncFence> nullFence = nullptr;
    ASSERT_EQ(bq->ReleaseBuffer(buffer, nullFence), GSERROR_OK);
    ASSERT_EQ(bq->bufferQueueCache_[sequence].state, BUFFER_STATE_RELEASED);
    ASSERT_NE(bq->bufferQueueCache_[sequence].fence, nullptr);
    ASSERT_FALSE(bq->bufferQueueCache_[sequence].fence->IsValid());
}

/*
 * Function: ReleaseBuffer
 * Type: Function
 * Rank: Important(2)
 * EnvConditions: N/A
 * CaseDescription: 1. request, flush and acquire buffer, then set a sync fence on the buffer
 *                  2. call ReleaseBuffer with a null fence
 *                  3. check ret is GSERROR_OK and the fence in cache is the buffer sync fence
 */
HWTEST_F(BufferQueueTest, ReleaseBufferNullFence002, TestSize.Level0)
{
    bq->CleanCache(false, nullptr);
    ASSERT_EQ(bq->SetQueueSize(SURFACE_MAX_QUEUE_SIZE), GSERROR_OK);

    IBufferProducer::RequestBufferReturnValue retval;
    GSError ret = bq->RequestBuffer(requestConfig, bedata, retval);
    ASSERT_EQ(ret, GSERROR_OK);
    uint32_t sequence = retval.sequence;

    sptr<SyncFence> acquireFence = SyncFence::INVALID_FENCE;
    ret = bq->FlushBuffer(sequence, bedata, acquireFence, flushConfig);
    ASSERT_EQ(ret, GSERROR_OK);

    sptr<SurfaceBuffer> buffer;
    sptr<SyncFence> releaseFence = SyncFence::INVALID_FENCE;
    ret = bq->AcquireBuffer(buffer, releaseFence, timestamp, damages);
    ASSERT_EQ(ret, GSERROR_OK);
    ASSERT_NE(buffer, nullptr);
    ASSERT_EQ(buffer->GetSyncFence(), nullptr);

    buffer->SetAndMergeSyncFence(SyncFence::INVALID_FENCE);
    ASSERT_EQ(buffer->GetSyncFence(), SyncFence::INVALID_FENCE);

    sptr<SyncFence> nullFence = nullptr;
    ASSERT_EQ(bq->ReleaseBuffer(buffer, nullFence), GSERROR_OK);
    ASSERT_EQ(bq->bufferQueueCache_[sequence].state, BUFFER_STATE_RELEASED);
    ASSERT_EQ(bq->bufferQueueCache_[sequence].fence, SyncFence::INVALID_FENCE);
}
} // namespace OHOS::Rosen
