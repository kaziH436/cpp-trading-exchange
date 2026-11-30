#pragma once

#include <vector>
#include <cstddef>
#include <cstdint>    
#include <limits>     
#include <stdexcept>  
#include <new>
#include <utility>
using namespace std;
template <typename T>

class MemPool final {
public:
    using Index = std::uint32_t;
    static constexpr Index kInvalidIndex = std::numeric_limits<Index>::max();

    // edited: marker stored in tracking[i] while slot i holds a live object
    static constexpr Index kOccupied = kInvalidIndex - 1;

    // edited: new constructor body. Chain every slot together: 0 -> 1 -> 2 -> ... -> end
    explicit MemPool(size_t num_elems): slots(num_elems), tracking(num_elems), free_head(num_elems == 0 ? kInvalidIndex : 0) {   // edited
        if (num_elems > kOccupied) {   // edited: slot numbers must stay below the two markers
            throw invalid_argument("MemPool: too many elements");   // edited
        }   // edited
        for (size_t i = 0; i < num_elems; ++i) {   // edited
            tracking[i] = (i + 1 < num_elems) ? static_cast<Index>(i + 1) : kInvalidIndex;   // edited
        }   // edited
    }   // edited

    template <typename... Args>
    Index allocate(Args&&... args) {
        if (free_head == kInvalidIndex) {   // edited: no free slot left, the pool is full
            return kInvalidIndex;   // edited
        }   // edited
        const Index i = free_head;   // edited: the first free slot, no scanning
        void* raw_memory = slots[i].storage;   // edited: was slots[loop variable]
        T* obj = new (raw_memory)
            T(std::forward<Args>(args)...);
        free_head = tracking[i];   // edited: move to the next free slot, after construction succeeds
        tracking[i] = kOccupied;   // edited: was in_use[i] = true
        return i;   // edited
    } // Time complexity O(1)   // edited: was O(n)

    // CHANGE: Added indexed access so OrderBook can retrieve an Order
    // using the index stored in PriceLevel or orderIdToIndex.
    T& get(Index index) {
        if (index >= slots.size() || tracking[index] != kOccupied) {   // edited: was !in_use[index]
            throw std::out_of_range(
                "MemPool: invalid index or slot is not in use");
        }

        return *reinterpret_cast<T*>(slots[index].storage);
    }

    // CHANGE: Added const access for read-only operations, such as printing.
    const T& get(Index index) const {
        if (index >= slots.size() || tracking[index] != kOccupied) {   // edited: was !in_use[index]
            throw std::out_of_range(
                "MemPool: invalid index or slot is not in use");
        }

        return *reinterpret_cast<const T*>(slots[index].storage);
    }

    // CHANGE: Now accepts a pool index instead of a T*.
    // OrderBook already has the index when an order is filled or canceled.
    void deallocate(Index index) noexcept {
        // CHANGE: An invalid index or unused slot is a no-op.
        if (index >= slots.size() || tracking[index] != kOccupied) {   // edited: was !in_use[index]
            return;
        }

        // CHANGE: Access the object directly by index, without searching
        // through every slot to find its memory address.
        reinterpret_cast<T*>(slots[index].storage)->~T();

        tracking[index] = free_head;   // edited: was in_use[index] = false. The freed slot points at the old head
        free_head = index;   // edited: and becomes the new head of the free chain
    } // Time complexity O(1)

    MemPool() = delete;
    MemPool(const MemPool&) = delete;
    MemPool(MemPool&&) = delete;
    MemPool& operator=(const MemPool&) = delete;
    MemPool& operator=(MemPool&&) = delete;

private:
    struct Slot {
        // Stores bytes for one T and ensures appropriate alignment.
        alignas(T) byte storage[sizeof(T)];
    };

    vector<Slot> slots;
    vector<Index> tracking;   // edited: replaces vector<bool> in_use. Free slot: number of the next free slot (or kInvalidIndex). Used slot: kOccupied
    Index free_head;   // edited: first free slot, or kInvalidIndex when the pool is full
};