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

    static constexpr Index kOccupied = kInvalidIndex - 1; // no. just before invalid no.

    explicit MemPool(size_t num_elems): slots(num_elems), trackingFreeSlot(num_elems), first_free_slot(num_elems == 0 ? kInvalidIndex : 0) {   
        for (size_t i = 0; i < num_elems; ++i) {   
            trackingFreeSlot[i] = (i + 1 < num_elems) ? static_cast<Index>(i + 1) : kInvalidIndex;  
        }   
    }   

    template <typename... Args>
    Index allocate(Args&&... args) {
        if (first_free_slot == kInvalidIndex) {   
            return kInvalidIndex;  
        }  
        const Index i = first_free_slot;   
        void* raw_memory = slots[i].storage;  
        T* obj = new (raw_memory)
            T(std::forward<Args>(args)...);
        first_free_slot = trackingFreeSlot[i];  // move the first_free_slot head forward
        trackingFreeSlot[i] = kOccupied;  
        return i;   
    } // Time complexity O(1) 

    // OrderBook can retrieve an Order
    T& get(Index index) {
        if (index >= slots.size() || trackingFreeSlot[index] != kOccupied) {   
            throw std::out_of_range(
                "MemPool: invalid index or slot is not in use");
        }
        return *reinterpret_cast<T*>(slots[index].storage);
    }

    // OrderBook has the index when an order is filled or canceled
    void deallocate(Index index) noexcept {
        if (index >= slots.size() || trackingFreeSlot[index] != kOccupied) {   
            return;
        }
        reinterpret_cast<T*>(slots[index].storage)->~T();

        trackingFreeSlot[index] = first_free_slot;   
        first_free_slot = index;   
    } 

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
    vector<Index> trackingFreeSlot;   
    Index first_free_slot;  
};