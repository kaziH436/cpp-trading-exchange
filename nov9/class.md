# Quiz 

for the order book implementation, when does the tick-indexed array outperform heap data structure? 
When orders prices are very far from each other, minHeap or maxHeap is better?



## Multi-threaded process 
- heap memory: large region of memory used for dynamic allocation — for data whose size or lifetime isn’t known until runtime
- stack memory: stores local variables, function parameters, and function call information (such as return addresses)
- global/static variables 
- a program is a executable file 
- a process is a program that is currently in execution within an operating system
- Thread is a execution of a process
- threads are within processes 
- Each thread in a process gets its own private stack, while all threads in the same process share a single heap

- The operating system will have a virtual memory space mapping for each process so even if the processes are accessing the same data structure, the os makes the mapping
- Threadscheduler will schedule what thread will run for how long
- note: worker thread are background long running threads

- jthread: not have to worry about leaving a thread going on
- C++ atomics:
    - atomic read and write 
    - fetch_add: will only add that variable and at that time, no other thread will access it in the meantime

- Mutex:
    - data structure is locked when something modifies it 
    - frees lock once done 

