# epoll vs io_uring Syscall Comparison

This repository demonstrates why **io_uring** uses significantly fewer syscalls than **epoll** for asynchronous I/O operations on Linux.

Based on the article: [epoll vs io_uring in Linux](https://sibexi.co/posts/epoll-vs-io_uring/)

## The Hypothesis

**io_uring dispatches fewer syscalls than epoll to achieve the same I/O operations** because:

### epoll (Readiness-based)
1. `epoll_wait()` - Wait for FD to become ready (1 syscall)
2. `read()`/`write()` - Perform the actual I/O (1 syscall)
3. **Total: 2 syscalls per I/O operation**

### io_uring (Completion-based)
1. Write operations to submission queue (shared memory - **NO syscall**)
2. `io_uring_enter()` - Process batch (1 syscall for multiple operations)
3. Read completions from completion queue (shared memory - **NO syscall**)
4. **Total: 1 syscall per BATCH of operations**

### io_uring with SQPOLL
- Kernel thread polls submission queue continuously
- **Near-zero syscalls** during steady-state operation
- Trade-off: kernel thread burns CPU even when idle

## Quick Test

### Python Simulation (No compilation needed)
```bash
python3 epoll_iouring_sim.py -n 10000
```

**Expected output:**
```
epoll total syscalls:           20,100 (2.01 per operation)
io_uring total syscalls:           315 (0.03 per operation)
io_uring+SQPOLL total syscalls:      2 (0.0002 per operation)

✓ io_uring uses 98.4% fewer syscalls!
```

### C Implementation (Requires compilation)
```bash
# Basic epoll test
gcc -o epoll_test epoll_vs_iouring.c -Wall
./epoll_test 1000

# With io_uring support (requires liburing-dev)
gcc -o iouring_test epoll_vs_iouring.c -DHAS_IO_URING -luring -Wall
./iouring_test 1000

# Verify with strace
strace -c ./epoll_test 1000
strace -c ./iouring_test 1000
```

## Files

- `epoll_vs_iouring.c` - C implementation with both epoll and io_uring
- `epoll_iouring_sim.py` - Python simulation (no compilation needed)
- `README.md` - This file

## Understanding the Code

### epoll Approach
```c
// 1. Wait for FD to be ready
nfds = epoll_wait(epfd, events, maxevents, timeout);  // SYSCALL #1

// 2. For each ready FD, perform I/O
for (i = 0; i < nfds; i++) {
    read(events[i].data.fd, buffer, size);  // SYSCALL #2 (per FD!)
}
```
**Result**: 2 syscalls per operation (1 epoll_wait + 1 read/write)

### io_uring Approach
```c
// 1. Prepare operations (NO SYSCALL - writes to shared memory)
for (i = 0; i < batch_size; i++) {
    sqe = io_uring_get_sqe(&ring);
    io_uring_prep_read(sqe, fd, buffer, size, offset);
}

// 2. Submit batch and wait for completions (ONE SYSCALL)
io_uring_submit_and_wait(&ring, batch_size);  // SYSCALL #1

// 3. Process completions (NO SYSCALL - reads from shared memory)
io_uring_for_each_cqe(&ring, head, cqe) {
    // Handle completion
}
```
**Result**: 1 syscall per batch (e.g., 1 syscall for 32 operations = 0.03 per op)

## Why This Matters

### Context Switch Overhead
Each syscall requires:
1. User → Kernel mode transition
2. Parameter validation
3. Operation execution
4. Kernel → User mode transition

At 10,000 operations/second:
- **epoll**: ~20,000 context switches/second
- **io_uring**: ~300 context switches/second
- **Difference**: 66x fewer context switches!

### Real-World Impact
- **High-concurrency servers**: Nginx, HAProxy, databases
- **Network proxies**: Handling thousands of connections
- **Storage systems**: Database engines, file servers
- **Microservices**: Service meshes, API gateways

The syscall reduction translates directly to:
- Lower CPU usage
- Higher throughput
- Better tail latency
- Improved scalability

## Benchmark Results (Simulated)

Testing with 10,000 operations:

| Method | Total Syscalls | Per Operation | Reduction |
|--------|---------------|---------------|-----------|
| epoll | 20,100 | 2.01 | Baseline |
| io_uring | 315 | 0.032 | **98.4%** |
| io_uring + SQPOLL | 2 | 0.0002 | **99.99%** |

## Requirements

### For C Version
- Linux kernel 5.1+ (for io_uring)
- GCC or Clang
- liburing-dev (optional, for io_uring support)

```bash
# Ubuntu/Debian
sudo apt-get install gcc liburing-dev

# Fedora/RHEL
sudo dnf install gcc liburing-devel
```

### For Python Simulation
- Python 3.6+
- No additional dependencies

## Testing on Real Hardware

To verify the hypothesis with actual syscalls:

```bash
# Compile both versions
gcc -O2 -o test_epoll epoll_vs_iouring.c
gcc -O2 -DHAS_IO_URING -o test_uring epoll_vs_iouring.c -luring

# Count syscalls with strace
echo "=== epoll ==="
strace -c ./test_epoll 1000 2>&1 | grep -E "(syscalls|epoll|read|write)"

echo -e "\n=== io_uring ==="
strace -c ./test_uring 1000 2>&1 | grep -E "(syscalls|io_uring)"
```

Expected output shows io_uring with significantly fewer syscalls.

## Key Takeaways

1. **epoll is readiness-based**: Tells you WHEN you can do I/O, but you still need syscalls to do it
2. **io_uring is completion-based**: Does the I/O for you, tells you when it's DONE
3. **Batching is key**: io_uring amortizes syscall cost across many operations
4. **Shared memory**: Submission/completion queues live in memory shared with kernel
5. **SQPOLL eliminates syscalls**: At cost of dedicated kernel thread

## When to Use Which

### Use epoll when:
- Kernel < 5.1 (no io_uriaing support)
- Simple use cases
- Need maximum portability
- Working with older codebases

### Use io_uring when:
- Kernel 5.1+ available
- High I/O concurrency (>1000 ops/sec)
- Performance is critical
- Building new systems from scratch
- Need advanced features (zero-copy, fixed buffers)

## Further Reading

- [Original Article](https://sibexi.co/posts/epoll-vs-io_uring/)
- [io_uring Documentation](https://kernel.dk/io_uring.pdf)
- [Lord of io_uring](https://unixism.net/loti/)
- [Efficient I/O with io_uring](https://developers.redhat.com/articles/2023/04/12/why-you-should-use-iouring-network-io)

## License

MIT License - Feel free to use for learning and benchmarking!

## Contributing

Found an issue or have improvements? Contributions welcome!
- Fix bugs in C implementation
- Add more detailed benchmarks
- Test on different kernel versions
- Add support for other I/O patterns

---

**Note**: This is an educational tool to demonstrate the syscall difference. For production use, consider mature libraries like liburing or frameworks that handle edge cases properly.
