// psram_allocator.h — C++23 PSRAM allocator and checked raw blocks.
//
// The board has 8 MB of external PSRAM.  Peripheral code may put large,
// long-lived buffers there, while latency-critical UI/task stacks stay in
// internal RAM.  The allocator keeps the standard allocator contract and also
// exposes a checked API returning std::expected, because the firmware is built
// with -fno-exceptions.
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <span>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <esp_heap_caps.h>
#include <esp32-hal-psram.h>

namespace jet::mem {

using Error = std::errc;

namespace detail {

inline constexpr std::size_t kMinAlignment = alignof(void*);
inline constexpr std::size_t kMaxAlignment = 4096;

[[nodiscard]] inline constexpr bool is_power_of_two(std::size_t v) noexcept {
  return v != 0 && (v & (v - 1)) == 0;
}

// ps_malloc() is a thin wrapper around heap_caps_malloc(MALLOC_CAP_SPIRAM).
// Use it when the requested alignment is satisfied by the normal malloc
// alignment; otherwise use heap_caps_aligned_alloc().
[[nodiscard]] inline std::expected<void*, Error> allocate_bytes(
    std::size_t bytes, std::size_t alignment = alignof(std::max_align_t)) noexcept {
  if (bytes == 0) return static_cast<void*>(nullptr);
  if (!is_power_of_two(alignment) || alignment > kMaxAlignment) {
    return std::unexpected(Error::invalid_argument);
  }
  const std::size_t want = alignment < kMinAlignment ? kMinAlignment : alignment;

  void* p = nullptr;
  if (want <= alignof(void*)) p = ps_malloc(bytes);
  if (!p) p = heap_caps_aligned_alloc(want, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) return std::unexpected(Error::not_enough_memory);
  return p;
}

inline void deallocate_bytes(void* p) noexcept {
  if (p) heap_caps_free(p);
}

}  // namespace detail

// RAII block of raw PSRAM.  Useful for FreeRTOS static queues/ring buffers,
// I2S/DMA descriptors and other C APIs that need a byte pointer rather than
// a C++ container.
class Block {
 public:
  Block() noexcept = default;
  ~Block() { reset(); }

  Block(const Block&) = delete;
  Block& operator=(const Block&) = delete;

  Block(Block&& other) noexcept : data_(other.data_), size_(other.size_) {
    other.data_ = nullptr;
    other.size_ = 0;
  }

  Block& operator=(Block&& other) noexcept {
    if (this != &other) {
      reset();
      data_ = other.data_;
      size_ = other.size_;
      other.data_ = nullptr;
      other.size_ = 0;
    }
    return *this;
  }

  [[nodiscard]] static std::expected<Block, Error> create(
      std::size_t bytes, std::size_t alignment = alignof(std::max_align_t)) noexcept {
    auto p = detail::allocate_bytes(bytes, alignment);
    if (!p) return std::unexpected(p.error());
    Block b;
    b.data_ = *p;
    b.size_ = bytes;
    return b;
  }

  void reset() noexcept {
    detail::deallocate_bytes(data_);
    data_ = nullptr;
    size_ = 0;
  }

  [[nodiscard]] void* data() const noexcept { return data_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return data_ == nullptr || size_ == 0; }
  [[nodiscard]] std::span<std::byte> bytes() const noexcept {
    return {static_cast<std::byte*>(data_), size_};
  }
  explicit operator bool() const noexcept { return !empty(); }

 private:
  void* data_ = nullptr;
  std::size_t size_ = 0;
};

// Standard-conforming allocator for std::vector, std::basic_string,
// allocate_shared, etc.  allocate() follows the standard allocator contract:
// with exceptions disabled an allocation failure terminates, exactly like
// operator new.  Use try_allocate() when a recoverable error is required.
template <class T>
class PsramAllocator {
 public:
  using value_type = T;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using propagate_on_container_copy_assignment = std::true_type;
  using propagate_on_container_move_assignment = std::true_type;
  using propagate_on_container_swap = std::true_type;
  using is_always_equal = std::true_type;

  template <class U>
  struct rebind {
    using other = PsramAllocator<U>;
  };

  constexpr PsramAllocator() noexcept = default;
  template <class U>
  constexpr PsramAllocator(const PsramAllocator<U>&) noexcept {}

  [[nodiscard]] T* allocate(size_type n) {
    auto p = try_allocate(n);
    if (!p) std::terminate();
    return *p;
  }

  [[nodiscard]] std::expected<T*, Error> try_allocate(size_type n) const noexcept {
    if (n > max_size()) return std::unexpected(Error::value_too_large);
    if (n == 0) return static_cast<T*>(nullptr);
    auto p = detail::allocate_bytes(n * sizeof(T), alignof(T));
    if (!p) return std::unexpected(p.error());
    return static_cast<T*>(*p);
  }

  void deallocate(T* p, size_type) noexcept { detail::deallocate_bytes(p); }

  [[nodiscard]] constexpr size_type max_size() const noexcept {
    return std::numeric_limits<size_type>::max() / sizeof(T);
  }

  template <class U>
  [[nodiscard]] bool operator==(const PsramAllocator<U>&) const noexcept { return true; }
  template <class U>
  [[nodiscard]] bool operator!=(const PsramAllocator<U>&) const noexcept { return false; }
};

template <class T>
using PsramVector = std::vector<T, PsramAllocator<T>>;

template <class T>
struct PsramDeleter {
  void operator()(T* p) const noexcept {
    if (!p) return;
    p->~T();
    detail::deallocate_bytes(p);
  }
};

template <class T>
using PsramUniquePtr = std::unique_ptr<T, PsramDeleter<T>>;

// Checked construction of one object in PSRAM.  The constructor itself still
// runs under the project's -fno-exceptions rule.
template <class T, class... Args>
[[nodiscard]] std::expected<PsramUniquePtr<T>, Error> make_unique_psram(Args&&... args) {
  auto p = detail::allocate_bytes(sizeof(T), alignof(T));
  if (!p) return std::unexpected(p.error());
  T* obj = std::construct_at(static_cast<T*>(*p), std::forward<Args>(args)...);
  return PsramUniquePtr<T>(obj);
}

// std::pmr bridge: std::pmr::vector<T> v(&jet::mem::psram_resource());
// do_allocate() must satisfy the standard memory_resource contract and
// therefore terminates on failure; use detail::allocate_bytes() directly for
// checked allocation.
class PsramMemoryResource final : public std::pmr::memory_resource {
 public:
  [[nodiscard]] std::expected<void*, Error> try_allocate(
      std::size_t bytes, std::size_t alignment = alignof(std::max_align_t)) noexcept {
    return detail::allocate_bytes(bytes, alignment);
  }

 private:
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    auto p = detail::allocate_bytes(bytes, alignment);
    if (!p) std::terminate();
    return *p;
  }

  void do_deallocate(void* p, std::size_t, std::size_t) override {
    detail::deallocate_bytes(p);
  }

  [[nodiscard]] bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }
};

inline PsramMemoryResource& psram_resource() noexcept {
  static PsramMemoryResource resource;
  return resource;
}

// Small boot-time smoke test for the checked paths.  It allocates and frees
// a few bytes; it is intentionally not a std::vector test because the
// standard container API has no way to return std::expected.
inline bool self_test() noexcept {
  PsramAllocator<std::uint32_t> allocator;
  auto p = allocator.try_allocate(64);
  if (!p) return false;
  for (std::size_t i = 0; i < 64; ++i) (*p)[i] = 0x5A5A0000u + static_cast<std::uint32_t>(i);
  allocator.deallocate(*p, 64);

  auto ptr = make_unique_psram<std::uint32_t>(0x12345678u);
  if (!ptr || **ptr != 0x12345678u) return false;

  auto raw = psram_resource().try_allocate(64, 16);
  if (!raw) return false;
  detail::deallocate_bytes(*raw);
  return true;
}

static_assert(std::allocator_traits<PsramAllocator<int>>::is_always_equal::value);
static_assert(std::is_same_v<std::allocator_traits<PsramAllocator<int>>::value_type, int>);

}  // namespace jet::mem
