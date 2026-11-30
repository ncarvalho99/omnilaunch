#pragma once
// Caller-owned backing storage for GPU memory blocks (Allocation Resilience).
//
// Why: deko3d 0.5.0 allocates a block's backing memory inside
// MemBlock::initialize() through its device allocation callback, and in a
// release build a NULL result is turned into svcBreak (RaiseError is
// [[noreturn]]) before dkMemBlockCreate can return an empty handle. Passing the
// storage in (dk::MemBlockMaker::setStorage) lets the caller make the large
// allocation first, nonfatally, and decline to create the block when it fails.
//
// What this does NOT cover (still fatal in deko3d): the 80-byte MemBlock object
// allocated inside dkMemBlockCreate, and nvMapCreate / nvAddressSpaceMap
// failures. See memory architecture and allocation resilience design.
//
// Lifetime contract (libnx nvMapCreate/nvMapClose, deko3d MemBlock::destroy):
// the block must be destroyed (which closes the nvmap object and restores the
// memory attribute) BEFORE the storage is freed, and the storage must stay
// valid for as long as the GPU may touch it. leak() abandons both.
//
// Header-only and backend-neutral so the same code is exercised by host tests
// with a stand-in Block/Traits and used on the console with deko3d types.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <utility>

namespace nxui {

enum class BackingStatus : std::uint8_t {
    Ok = 0,
    ZeroSize,
    TooLarge,            // does not fit the uint32_t block size after rounding
    BadAlignment,        // alignment is zero or not a power of two
    BackingUnavailable,  // the nonfatal storage allocation returned NULL
    BlockCreateFailed,   // storage was obtained but no block could be made
};

inline const char* backingStatusName(BackingStatus s) noexcept {
    switch (s) {
    case BackingStatus::Ok: return "ok";
    case BackingStatus::ZeroSize: return "zero-size";
    case BackingStatus::TooLarge: return "too-large";
    case BackingStatus::BadAlignment: return "bad-alignment";
    case BackingStatus::BackingUnavailable: return "backing-unavailable";
    case BackingStatus::BlockCreateFailed: return "block-create-failed";
    }
    return "?";
}

// Round size up to a multiple of align (a power of two) without overflowing.
// out is 0 unless the result is Ok.
inline BackingStatus roundUpBacking(std::uint64_t size, std::uint32_t align,
                                    std::uint32_t& out) noexcept {
    out = 0;
    if (align == 0 || (align & (align - 1u)) != 0)
        return BackingStatus::BadAlignment;
    if (size == 0)
        return BackingStatus::ZeroSize;
    if (size > UINT32_MAX)
        return BackingStatus::TooLarge;
    const std::uint64_t a = align;
    const std::uint64_t rounded = ((size + a - 1u) / a) * a;  // size <= 2^32-1: no u64 overflow
    if (rounded > UINT32_MAX)
        return BackingStatus::TooLarge;
    out = static_cast<std::uint32_t>(rounded);
    return BackingStatus::Ok;
}

// Traits requirements (all noexcept):
//   static void* allocate(std::size_t align, std::size_t size);  // NULL on failure, never aborts
//   static void  deallocate(void* p);
//   static void  destroyBlock(Block& b);   // destroys the GPU object, leaves b empty
//   static void  moveBlock(Block& dst, Block& src); // dst (empty or destroyed first by the caller) takes src; src left empty
//   static void  leakBlock(Block& b);      // abandons the GPU object without destroying it
//   static bool  pinned();                 // true when GPU completion is unproven: nothing may be released
// Block must be default-constructible and explicitly convertible to bool.
template <class Block, class Traits>
class BackedBlock {
public:
    BackedBlock() noexcept = default;
    BackedBlock(const BackedBlock&) = delete;
    BackedBlock& operator=(const BackedBlock&) = delete;

    BackedBlock(BackedBlock&& o) noexcept : m_storage(o.m_storage), m_size(o.m_size) {
        Traits::moveBlock(m_block, o.m_block);
        o.m_storage = nullptr;
        o.m_size = 0;
    }
    BackedBlock& operator=(BackedBlock&& o) noexcept {
        if (this != &o) {
            reset();
            m_storage = o.m_storage;
            Traits::moveBlock(m_block, o.m_block);
            m_size = o.m_size;
            o.m_storage = nullptr;
            o.m_size = 0;
        }
        return *this;
    }
    ~BackedBlock() { reset(); }

    // make(void* storage, std::uint32_t alignedSize) -> Block. It is only called
    // after the nonfatal storage allocation succeeded.
    template <class Make>
    static BackedBlock create(std::uint64_t size, std::uint32_t align, Make&& make,
                              BackingStatus& status) {
        BackedBlock out;
        std::uint32_t rounded = 0;
        status = roundUpBacking(size, align, rounded);
        if (status != BackingStatus::Ok)
            return out;
        void* storage = Traits::allocate(align, rounded);
        if (!storage) {
            status = BackingStatus::BackingUnavailable;
            return out;
        }
        struct Guard {
            void* p;
            ~Guard() { if (p) Traits::deallocate(p); }
        } guard{storage};
        Block blk = make(storage, rounded);
        if (!static_cast<bool>(blk)) {
            status = BackingStatus::BlockCreateFailed;
            return out;  // guard frees the storage; nothing GPU-side exists
        }
        Traits::moveBlock(out.m_block, blk);
        out.m_storage = storage;
        out.m_size = rounded;
        guard.p = nullptr;
        status = BackingStatus::Ok;
        return out;
    }

    explicit operator bool() const noexcept { return static_cast<bool>(m_block); }
    Block& block() noexcept { return m_block; }
    const Block& block() const noexcept { return m_block; }
    void* storage() const noexcept { return m_storage; }
    std::uint32_t size() const noexcept { return m_size; }

    // Destroy the GPU object first, then release its storage. When GPU
    // completion is unproven (Traits::pinned()) this abandons both instead, so a
    // destructor or a move-assignment can never free memory the GPU may still
    // read, whichever owner happens to run it.
    void reset() noexcept {
        if (Traits::pinned()) {
            leak();
            return;
        }
        if (static_cast<bool>(m_block))
            Traits::destroyBlock(m_block);
        if (m_storage)
            Traits::deallocate(m_storage);
        m_storage = nullptr;
        m_size = 0;
    }

    // GPU completion could not be proven: neither the object nor the memory
    // behind it may be released. The pointer is relinquished, never freed.
    void leak() noexcept {
        Traits::leakBlock(m_block);
        m_storage = nullptr;
        m_size = 0;
    }

private:
    void* m_storage = nullptr;
    Block m_block{};
    std::uint32_t m_size = 0;
};

// Default nonfatal allocator for the console build and the host tests.
struct SystemBacking {
    static void* allocate(std::size_t align, std::size_t size) noexcept {
        return std::aligned_alloc(align, size);
    }
    static void deallocate(void* p) noexcept { std::free(p); }
    static bool pinned() noexcept { return false; }
};

}  // namespace nxui
