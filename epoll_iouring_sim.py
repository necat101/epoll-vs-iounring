#!/usr/bin/env python3
"""
epoll vs io_uring Syscall Simulation
Simulates the syscall difference between epoll and io_uring

Based on: https://sibexi.co/posts/epoll-vs-io_uring/

This Python script simulates the syscall patterns to demonstrate
why io_uring uses fewer syscalls than epoll.
"""

import time
from dataclasses import dataclass
from typing import List
import argparse


@dataclass
class SyscallStats:
    """Track syscall statistics"""
    epoll_wait: int = 0
    read_write: int = 0
    epoll_ctl: int = 0
    io_uring_setup: int = 0
    io_uring_enter: int = 0
    io_uring_register: int = 0
    
    @property
    def epoll_total(self) -> int:
        return self.epoll_wait + self.read_write + self.epoll_ctl
    
    @property
    def iouring_total(self) -> int:
        return self.io_uring_setup + self.io_uring_enter + self.io_uring_register
    
    def epoll_per_op(self, operations: int) -> float:
        return self.epoll_total / operations if operations > 0 else 0
    
    def iouring_per_op(self, operations: int) -> float:
        return self.iouring_total / operations if operations > 0 else 0


def simulate_epoll(num_operations: int, batch_size: int = 1) -> SyscallStats:
    """
    Simulate epoll syscall pattern:
    - 1x epoll_ctl per FD (one-time setup)
    - 1x epoll_wait per batch of events
    - 1x read/write per operation
    
    With epoll, you MUST call read/write after epoll_wait returns,
    resulting in 2 syscalls per I/O operation (best case).
    """
    stats = SyscallStats()
    
    # One-time setup: register file descriptors
    # In real code: epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev)
    stats.epoll_ctl = 100  # Assume 100 FDs registered
    
    operations_completed = 0
    
    while operations_completed < num_operations:
        # Wait for events (blocks until FDs are ready)
        # In real code: epoll_wait(epfd, events, maxevents, timeout)
        stats.epoll_wait += 1
        
        # Process batch of ready FDs
        # Each ready FD requires a separate read/write syscall
        batch = min(batch_size, num_operations - operations_completed)
        
        for _ in range(batch):
            # In real code: read(fd, buffer, size) or write(fd, buffer, size)
            stats.read_write += 1
            operations_completed += 1
    
    return stats


def simulate_io_uring(num_operations: int, batch_size: int = 32) -> SyscallStats:
    """
    Simulate io_uring syscall pattern:
    - 1x io_uring_setup (one-time)
    - 1x io_uring_register (optional, for buffer registration)
    - 1x io_uring_enter per BATCH (submit + reap completions)
    
    With io_uring, you submit multiple operations to a shared memory ring,
    then make ONE syscall to process the entire batch. The kernel processes
    operations asynchronously and posts completions to another ring.
    """
    stats = SyscallStats()
    
    # One-time setup
    # In real code: io_uring_setup(entries, &params)
    stats.io_uring_setup = 1
    
    # Optional: register buffers for zero-copy
    # In real code: io_uring_register(ring_fd, IORING_REGISTER_BUFFERS, ...)
    stats.io_uring_register = 1
    
    operations_completed = 0
    operations_submitted = 0
    
    while operations_completed < num_operations:
        # Submit a batch of operations to submission queue (SQ)
        # NO SYSCALL HERE - just writing to shared memory!
        batch = min(batch_size, num_operations - operations_submitted)
        operations_submitted += batch
        
        # ONE syscall processes the entire batch and reaps completions
        # In real code: io_uring_enter(ring_fd, to_submit, min_complete, flags)
        # This single syscall:
        # 1. Tells kernel to process 'to_submit' SQEs
        # 2. Waits for 'min_complete' CQEs
        # 3. Returns with completions ready
        stats.io_uring_enter += 1
        
        # Process completions (NO SYSCALL - reading from shared memory!)
        operations_completed += batch
    
    return stats


def simulate_io_uring_sqpoll(num_operations: int) -> SyscallStats:
    """
    Simulate io_uring with SQPOLL:
    - 1x io_uring_setup with IORING_SETUP_SQPOLL
    - NEAR ZERO syscalls during steady state
    
    With SQPOLL, a kernel thread polls the submission queue continuously,
    eliminating the need for io_uring_enter() syscalls during operation.
    Trade-off: kernel thread burns CPU even when idle.
    """
    stats = SyscallStats()
    
    # Setup with SQPOLL flag
    stats.io_uring_setup = 1
    stats.io_uring_register = 1
    
    # During steady state: NO SYSCALLS!
    # Kernel thread polls SQ and processes operations automatically
    # Application just:
    # 1. Writes to SQ (shared memory, no syscall)
    # 2. Reads from CQ (shared memory, no syscall)
    
    # Only syscalls are for setup and teardown
    # For this simulation, we'll count 2 syscalls total (setup + register)
    
    return stats


def print_comparison(epoll_stats: SyscallStats, iouring_stats: SyscallStats, 
                     iouring_sqpoll_stats: SyscallStats, num_ops: int):
    """Print comparison table"""
    print("\n" + "=" * 80)
    print("SYSCALL COMPARISON: epoll vs io_uring")
    print("=" * 80)
    print(f"\nTest parameters:")
    print(f"  Operations: {num_ops:,}")
    print(f"  Batch size: 32 (io_uring)")
    print()
    
    print("epoll syscall breakdown:")
    print(f"  epoll_ctl (setup):     {epoll_stats.epoll_ctl:>10,}")
    print(f"  epoll_wait:            {epoll_stats.epoll_wait:>10,}")
    print(f"  read/write:            {epoll_stats.read_write:>10,}")
    print(f"  {'─' * 40}")
    print(f"  TOTAL:                 {epoll_stats.epoll_total:>10,}")
    print(f"  Per operation:         {epoll_stats.epoll_per_op(num_ops):>10.2f}")
    print()
    
    print("io_uring syscall breakdown:")
    print(f"  io_uring_setup:        {iouring_stats.io_uring_setup:>10,}")
    print(f"  io_uring_register:     {iouring_stats.io_uring_register:>10,}")
    print(f"  io_uring_enter:        {iouring_stats.io_uring_enter:>10,}")
    print(f"  {'─' * 40}")
    print(f"  TOTAL:                 {iouring_stats.iouring_total:>10,}")
    print(f"  Per operation:         {iouring_stats.iouring_per_op(num_ops):>10.3f}")
    print()
    
    print("io_uring with SQPOLL:")
    print(f"  io_uring_setup:        {iouring_sqpoll_stats.io_uring_setup:>10,}")
    print(f"  io_uring_register:     {iouring_sqpoll_stats.io_uring_register:>10,}")
    print(f"  io_uring_enter:        {iouring_sqpoll_stats.io_uring_enter:>10,}")
    print(f"  {'─' * 40}")
    print(f"  TOTAL:                 {iouring_sqpoll_stats.iouring_total:>10,}")
    print(f"  Per operation:         {iouring_sqpoll_stats.iouring_per_op(num_ops):>10.4f}")
    print()
    
    # Calculate savings
    epoll_total = epoll_stats.epoll_total
    iouring_total = iouring_stats.iouring_total
    sqpoll_total = iouring_sqpoll_stats.iouring_total
    
    savings = ((epoll_total - iouring_total) / epoll_total) * 100
    savings_sqpoll = ((epoll_total - sqpoll_total) / epoll_total) * 100
    
    print("=" * 80)
    print("RESULTS:")
    print("=" * 80)
    print(f"epoll total syscalls:           {epoll_total:>12,}")
    print(f"io_uring total syscalls:        {iouring_total:>12,} ({savings:>5.1f}% reduction)")
    print(f"io_uring+SQPOLL total syscalls:  {sqpoll_total:>12,} ({savings_sqpoll:>5.1f}% reduction)")
    print()
    
    print("KEY INSIGHT:")
    print("  • epoll requires 2 syscalls per I/O operation (wait + read/write)")
    print("  • io_uring batches operations: 1 syscall per 32 operations")
    print("  • io_uring with SQPOLL: near-zero syscalls (kernel thread polls)")
    print()
    print("  This is why io_uring achieves better performance under high I/O load:")
    print("  Fewer context switches = less CPU overhead = higher throughput")
    print("=" * 80)


def main():
    parser = argparse.ArgumentParser(
        description="Simulate syscall difference between epoll and io_uring",
        epilog="Based on: https://sibexi.co/posts/epoll-vs-io_uring/"
    )
    parser.add_argument(
        "-n", "--operations",
        type=int,
        default=10000,
        help="Number of I/O operations to simulate (default: 10000)"
    )
    parser.add_argument(
        "-b", "--batch-size",
        type=int,
        default=32,
        help="Batch size for io_uring (default: 32)"
    )
    
    args = parser.parse_args()
    
    print("=" * 80)
    print("epoll vs io_uring Syscall Simulation")
    print("=" * 80)
    print()
    print("This simulation demonstrates WHY io_uring uses fewer syscalls than epoll:")
    print()
    print("epoll model (readiness-based):")
    print("  1. epoll_wait() → kernel tells you FD is ready")
    print("  2. read()/write() → you perform the I/O")
    print("  Result: 2 syscalls per operation")
    print()
    print("io_uring model (completion-based):")
    print("  1. Write operations to submission queue (shared memory, NO syscall)")
    print("  2. io_uring_enter() → kernel processes batch")
    print("  3. Read completions from completion queue (shared memory, NO syscall)")
    print("  Result: 1 syscall per BATCH of operations")
    print()
    
    # Run simulations
    epoll_stats = simulate_epoll(args.operations, batch_size=1)
    iouring_stats = simulate_io_uring(args.operations, args.batch_size)
    iouring_sqpoll_stats = simulate_io_uring_sqpoll(args.operations)
    
    # Print results
    print_comparison(epoll_stats, iouring_stats, iouring_sqpoll_stats, args.operations)
    
    print()
    print("To verify with real code, compile and run:")
    print("  gcc -o epoll_test epoll_vs_iouring.c")
    print("  strace -c ./epoll_test 1000")
    print()
    print("With io_uring (if kernel supports it):")
    print("  gcc -o iouring_test epoll_vs_iouring.c -DHAS_IO_URING -luring")
    print("  strace -c ./iouring_test 1000")
    print()


if __name__ == "__main__":
    main()
