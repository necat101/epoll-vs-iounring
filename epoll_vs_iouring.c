/*
 * epoll vs io_uring Syscall Comparison Test
 * 
 * This program tests the hypothesis from:
 * https://sibexi.co/posts/epoll-vs-io_uring/
 * 
 * Hypothesis: io_uring dispatches fewer syscalls than epoll to achieve
 * the same I/O operations because:
 * - epoll: 2 syscalls per I/O (epoll_wait + read/write)
 * - io_uring: 1 syscall per BATCH (can handle multiple operations)
 * 
 * Test methodology:
 * 1. Create N pipes for I/O testing
 * 2. Test with epoll: register, wait, read (count syscalls)
 * 3. Test with io_uring: submit batch, wait for completions (count syscalls)
 * 4. Compare syscall counts
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

#ifdef HAS_IO_URING
#include <liburing.h>
#endif

#define NUM_PIPES 100
#define BUFFER_SIZE 4096
#define NUM_OPERATIONS 1000

// Syscall counter (we'll use a simple approach - count in our code)
// In real testing, use: strace -c ./program
static int syscall_count = 0;

#define COUNT_SYSCALL() do { syscall_count++; } while(0)

// Test data
static char test_data[BUFFER_SIZE];

void init_test_data() {
    for (int i = 0; i < BUFFER_SIZE; i++) {
        test_data[i] = 'A' + (i % 26);
    }
}

// EPOLL TEST
int test_epoll(int num_ops) {
    int epfd;
    struct epoll_event ev, events[NUM_PIPES];
    int pipes[NUM_PIPES][2];
    char buffer[BUFFER_SIZE];
    int total_ops = 0;
    
    syscall_count = 0;
    
    // Create epoll instance
    epfd = epoll_create1(0);
    COUNT_SYSCALL();
    if (epfd == -1) {
        perror("epoll_create1");
        return -1;
    }
    
    // Create pipes and register them
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipe(pipes[i]) == -1) {
            perror("pipe");
            return -1;
        }
        
        // Make read end non-blocking
        int flags = fcntl(pipes[i][0], F_GETFL, 0);
        fcntl(pipes[i][0], F_SETFL, flags | O_NONBLOCK);
        
        // Register with epoll
        ev.events = EPOLLIN;
        ev.data.fd = pipes[i][0];
        if (epoll_ctl(epfd, EPOLL_CTL_ADD, pipes[i][0], &ev) == -1) {
            perror("epoll_ctl");
            return -1;
        }
        COUNT_SYSCALL();
        
        // Write initial data
        write(pipes[i][1], test_data, BUFFER_SIZE);
    }
    
    printf("EPOLL TEST: Starting %d operations on %d pipes\n", num_ops, NUM_PIPES);
    
    // Perform I/O operations
    while (total_ops < num_ops) {
        // Wait for events (1 syscall)
        int nfds = epoll_wait(epfd, events, NUM_PIPES, 100);
        COUNT_SYSCALL();
        
        if (nfds == -1) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }
        
        // Process events - each read is a syscall
        for (int i = 0; i < nfds && total_ops < num_ops; i++) {
            ssize_t n = read(events[i].data.fd, buffer, BUFFER_SIZE);
            COUNT_SYSCALL();
            
            if (n > 0) {
                total_ops++;
                
                // Write data back to keep pipe active (for continuous testing)
                // Find which pipe this is
                for (int j = 0; j < NUM_PIPES; j++) {
                    if (pipes[j][0] == events[i].data.fd) {
                        write(pipes[j][1], test_data, BUFFER_SIZE);
                        break;
                    }
                }
            }
        }
    }
    
    // Cleanup
    for (int i = 0; i < NUM_PIPES; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    close(epfd);
    
    printf("EPOLL TEST: Completed %d operations\n", total_ops);
    printf("EPOLL TEST: Total syscalls: %d\n", syscall_count);
    printf("EPOLL TEST: Syscalls per operation: %.2f\n", 
           (double)syscall_count / total_ops);
    
    return syscall_count;
}

#ifdef HAS_IO_URING
// IO_URING TEST
int test_io_uring(int num_ops) {
    struct io_uring ring;
    struct io_uring_sqe *sqe;
    struct io_uring_cqe *cqe;
    int pipes[NUM_PIPES][2];
    char buffers[NUM_PIPES][BUFFER_SIZE];
    int total_ops = 0;
    int pending = 0;
    
    syscall_count = 0;
    
    // Initialize io_uring
    if (io_uring_queue_init(256, &ring, 0) < 0) {
        fprintf(stderr, "io_uring_queue_init failed (kernel may not support io_uring)\n");
        return -1;
    }
    COUNT_SYSCALL(); // io_uring_setup
    
    // Create pipes
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipe(pipes[i]) == -1) {
            perror("pipe");
            return -1;
        }
        
        // Write initial data
        write(pipes[i][1], test_data, BUFFER_SIZE);
    }
    
    printf("\nIO_URING TEST: Starting %d operations on %d pipes\n", num_ops, NUM_PIPES);
    
    // Submit initial batch of reads
    for (int i = 0; i < NUM_PIPES && pending < num_ops; i++) {
        sqe = io_uring_get_sqe(&ring);
        if (!sqe) break;
        
        io_uring_prep_read(sqe, pipes[i][0], buffers[i], BUFFER_SIZE, 0);
        sqe->user_data = i;
        pending++;
    }
    
    // Submit the batch (1 syscall for multiple operations)
    io_uring_submit(&ring);
    COUNT_SYSCALL();
    
    // Process completions and submit new operations
    while (total_ops < num_ops) {
        // Wait for at least one completion (1 syscall can reap multiple)
        int ret = io_uring_wait_cqe(&ring, &cqe);
        COUNT_SYSCALL();
        
        if (ret < 0) {
            fprintf(stderr, "io_uring_wait_cqe failed\n");
            break;
        }
        
        // Process all available completions
        unsigned head;
        unsigned count = 0;
        
        io_uring_for_each_cqe(&ring, head, cqe) {
            count++;
            total_ops++;
            int idx = cqe->user_data;
            
            // Mark as seen
            io_uring_cqe_seen(&ring, cqe);
            
            // Submit new read to replace the completed one
            if (total_ops < num_ops) {
                sqe = io_uring_get_sqe(&ring);
                if (sqe) {
                    // Write data back to keep pipe active
                    write(pipes[idx][1], test_data, BUFFER_SIZE);
                    
                    io_uring_prep_read(sqe, pipes[idx][0], buffers[idx], BUFFER_SIZE, 0);
                    sqe->user_data = idx;
                }
            }
        }
        
        // Submit new operations (batch submit)
        if (count > 0) {
            io_uring_submit(&ring);
            COUNT_SYSCALL();
        }
    }
    
    // Cleanup
    io_uring_queue_exit(&ring);
    for (int i = 0; i < NUM_PIPES; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    
    printf("IO_URING TEST: Completed %d operations\n", total_ops);
    printf("IO_URING TEST: Total syscalls: %d\n", syscall_count);
    printf("IO_URING TEST: Syscalls per operation: %.2f\n", 
           (double)syscall_count / total_ops);
    
    return syscall_count;
}
#endif

int main(int argc, char *argv[]) {
    int num_ops = NUM_OPERATIONS;
    
    if (argc > 1) {
        num_ops = atoi(argv[1]);
        if (num_ops <= 0) num_ops = NUM_OPERATIONS;
    }
    
    printf("=================================================================\n");
    printf("epoll vs io_uring Syscall Comparison\n");
    printf("=================================================================\n");
    printf("Testing with %d operations on %d pipes\n", num_ops, NUM_PIPES);
    printf("Hypothesis: io_uring uses fewer syscalls per operation\n");
    printf("=================================================================\n\n");
    
    init_test_data();
    
    // Test epoll
    int epoll_syscalls = test_epoll(num_ops);
    
#ifdef HAS_IO_URING
    // Test io_uring
    int uring_syscalls = test_io_uring(num_ops);
    
    // Compare results
    printf("\n=================================================================\n");
    printf("RESULTS SUMMARY\n");
    printf("=================================================================\n");
    printf("epoll syscalls:     %d (%.2f per operation)\n", 
           epoll_syscalls, (double)epoll_syscalls / num_ops);
    printf("io_uring syscalls:  %d (%.2f per operation)\n", 
           uring_syscalls, (double)uring_syscalls / num_ops);
    
    if (uring_syscalls < epoll_syscalls) {
        double reduction = 100.0 * (epoll_syscalls - uring_syscalls) / epoll_syscalls;
        printf("\n✓ HYPOTHESIS CONFIRMED: io_uring uses %.1f%% fewer syscalls!\n", reduction);
        printf("  This is because io_uring batches operations in shared memory rings,\n");
        printf("  while epoll requires separate syscalls for wait + read/write.\n");
    } else {
        printf("\n✗ Hypothesis not confirmed in this test\n");
    }
#else
    printf("\n=================================================================\n");
    printf("io_uring not available (compile with -DHAS_IO_URING and link -luring)\n");
    printf("=================================================================\n");
#endif
    
    printf("=================================================================\n");
    
    return 0;
}
