/*
 * epoll vs io_uring Syscall Comparison Test - FIXED VERSION
 * 
 * Addresses code review feedback:
 * - Removes manual syscall counting (use strace -c for real measurements)
 * - Fixes io_uring error handling (checks cqe->res)
 * - Uses proper liburing patterns (io_uring_cq_advance)
 * - Checks all return values
 * - Prevents resource leaks
 * - Fixes O(N) lookup in epoll loop
 * - Prevents overshooting num_ops
 * 
 * Compile and test with:
 *   gcc -O2 -Wall -Wextra -o test_epoll epoll_vs_iouring_fixed.c
 *   strace -c ./test_epoll 1000
 * 
 * With io_uring:
 *   gcc -O2 -Wall -Wextra -DHAS_IO_URING epoll_vs_iouring_fixed.c -luring -o test_uring
 *   strace -c ./test_uring 1000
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

static char test_data[BUFFER_SIZE];

void init_test_data() {
    for (int i = 0; i < BUFFER_SIZE; i++) {
        test_data[i] = 'A' + (i % 26);
    }
}

// EPOLL TEST - FIXED VERSION
int test_epoll(int num_ops) {
    int epfd = -1;
    struct epoll_event ev, events[NUM_PIPES];
    int pipes[NUM_PIPES][2];
    char buffer[BUFFER_SIZE];
    int total_ops = 0;
    int ret = -1;
    
    // Initialize pipes array for cleanup
    for (int i = 0; i < NUM_PIPES; i++) {
        pipes[i][0] = -1;
        pipes[i][1] = -1;
    }
    
    // Create epoll instance
    epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd == -1) {
        perror("epoll_create1");
        goto cleanup;
    }
    
    // Create pipes and register them
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipe(pipes[i]) == -1) {
            perror("pipe");
            goto cleanup;
        }
        
        // Make read end non-blocking
        int flags = fcntl(pipes[i][0], F_GETFL, 0);
        if (flags == -1) {
            perror("fcntl F_GETFL");
            goto cleanup;
        }
        if (fcntl(pipes[i][0], F_SETFL, flags | O_NONBLOCK) == -1) {
            perror("fcntl F_SETFL");
            goto cleanup;
        }
        
        // Register with epoll - store index in data.u32 for O(1) lookup
        ev.events = EPOLLIN;
        ev.data.u32 = i;  // Store pipe index, not FD
        if (epoll_ctl(epfd, EPOLL_CTL_ADD, pipes[i][0], &ev) == -1) {
            perror("epoll_ctl");
            goto cleanup;
        }
        
        // Write initial data
        ssize_t written = write(pipes[i][1], test_data, BUFFER_SIZE);
        if (written != BUFFER_SIZE) {
            perror("write");
            goto cleanup;
        }
    }
    
    printf("EPOLL TEST: Starting %d operations on %d pipes\n", num_ops, NUM_PIPES);
    
    // Perform I/O operations
    while (total_ops < num_ops) {
        int nfds = epoll_wait(epfd, events, NUM_PIPES, 100);
        
        if (nfds == -1) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            goto cleanup;
        }
        
        for (int i = 0; i < nfds && total_ops < num_ops; i++) {
            int idx = events[i].data.u32;  // O(1) lookup instead of O(N)
            
            ssize_t n = read(pipes[idx][0], buffer, BUFFER_SIZE);
            if (n > 0) {
                total_ops++;
                
                // Write data back to keep pipe active
                ssize_t written = write(pipes[idx][1], test_data, BUFFER_SIZE);
                if (written != BUFFER_SIZE) {
                    perror("write");
                    goto cleanup;
                }
            } else if (n == 0) {
                // EOF
                fprintf(stderr, "Unexpected EOF on pipe %d\n", idx);
            } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                perror("read");
            }
        }
    }
    
    ret = 0;
    printf("EPOLL TEST: Completed %d operations\n", total_ops);

cleanup:
    // Cleanup - robust against partial initialization
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipes[i][0] != -1) close(pipes[i][0]);
        if (pipes[i][1] != -1) close(pipes[i][1]);
    }
    if (epfd != -1) close(epfd);
    
    return ret;
}

#ifdef HAS_IO_URING
// IO_URING TEST - FIXED VERSION
int test_io_uring(int num_ops) {
    struct io_uring ring;
    struct io_uring_sqe *sqe;
    struct io_uring_cqe *cqe;
    int pipes[NUM_PIPES][2];
    char buffers[NUM_PIPES][BUFFER_SIZE];
    int total_ops = 0;
    int ret = -1;
    
    // Initialize pipes array for cleanup
    for (int i = 0; i < NUM_PIPES; i++) {
        pipes[i][0] = -1;
        pipes[i][1] = -1;
    }
    
    memset(&ring, 0, sizeof(ring));
    
    // Initialize io_uring
    if (io_uring_queue_init(256, &ring, 0) < 0) {
        fprintf(stderr, "io_uring_queue_init failed (kernel may not support io_uring)\n");
        return -1;
    }
    
    // Create pipes
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipe(pipes[i]) == -1) {
            perror("pipe");
            goto cleanup;
        }
        
        // Write initial data
        ssize_t written = write(pipes[i][1], test_data, BUFFER_SIZE);
        if (written != BUFFER_SIZE) {
            perror("write");
            goto cleanup;
        }
    }
    
    printf("\nIO_URING TEST: Starting %d operations on %d pipes\n", num_ops, NUM_PIPES);
    
    // Submit initial batch of reads
    int pending = 0;
    for (int i = 0; i < NUM_PIPES && pending < num_ops; i++) {
        sqe = io_uring_get_sqe(&ring);
        if (!sqe) {
            fprintf(stderr, "io_uring_get_sqe failed: submission queue full\n");
            break;
        }
        
        io_uring_prep_read(sqe, pipes[i][0], buffers[i], BUFFER_SIZE, 0);
        sqe->user_data = i;
        pending++;
    }
    
    // Submit the batch - CHECK RETURN VALUE
    int submitted = io_uring_submit(&ring);
    if (submitted < 0) {
        fprintf(stderr, "io_uring_submit failed: %s\n", strerror(-submitted));
        goto cleanup;
    }
    
    // Process completions and submit new operations
    while (total_ops < num_ops) {
        // Wait for at least one completion
        int wait_ret = io_uring_wait_cqe(&ring, &cqe);
        if (wait_ret < 0) {
            fprintf(stderr, "io_uring_wait_cqe failed: %s\n", strerror(-wait_ret));
            goto cleanup;
        }
        
        // Process ALL available completions using proper pattern
        unsigned head;
        unsigned count = 0;
        
        io_uring_for_each_cqe(&ring, head, cqe) {
            // CRITICAL FIX: Check if we've reached our target
            if (total_ops >= num_ops) {
                break;
            }
            
            count++;
            
            // CRITICAL FIX: Check cqe->res for actual I/O result
            if (cqe->res > 0) {
                // Success - data was read
                total_ops++;
                int idx = cqe->user_data;
                
                // Submit new read to replace the completed one
                if (total_ops < num_ops) {
                    sqe = io_uring_get_sqe(&ring);
                    if (sqe) {
                        // Write data back to keep pipe active
                        ssize_t written = write(pipes[idx][1], test_data, BUFFER_SIZE);
                        if (written != BUFFER_SIZE) {
                            perror("write");
                            // Continue anyway - don't fail the whole test
                        }
                        
                        io_uring_prep_read(sqe, pipes[idx][0], buffers[idx], BUFFER_SIZE, 0);
                        sqe->user_data = idx;
                    }
                }
            } else if (cqe->res == 0) {
                // EOF
                fprintf(stderr, "EOF on operation\n");
            } else {
                // Error - cqe->res is negative errno
                fprintf(stderr, "Async read failed: %s\n", strerror(-cqe->res));
            }
        }
        
        // CRITICAL FIX: Advance CQ properly (more efficient than cqe_seen per item)
        if (count > 0) {
            io_uring_cq_advance(&ring, count);
            
            // Submit new operations
            int new_submitted = io_uring_submit(&ring);
            if (new_submitted < 0) {
                fprintf(stderr, "io_uring_submit failed: %s\n", strerror(-new_submitted));
                goto cleanup;
            }
        }
    }
    
    ret = 0;
    printf("IO_URING TEST: Completed %d operations\n", total_ops);

cleanup:
    io_uring_queue_exit(&ring);
    for (int i = 0; i < NUM_PIPES; i++) {
        if (pipes[i][0] != -1) close(pipes[i][0]);
        if (pipes[i][1] != -1) close(pipes[i][1]);
    }
    
    return ret;
}
#endif

int main(int argc, char *argv[]) {
    int num_ops = NUM_OPERATIONS;
    
    if (argc > 1) {
        num_ops = atoi(argv[1]);
        if (num_ops <= 0) num_ops = NUM_OPERATIONS;
    }
    
    printf("=================================================================\n");
    printf("epoll vs io_uring - FIXED VERSION\n");
    printf("=================================================================\n");
    printf("Testing with %d operations\n", num_ops);
    printf("\nThis version fixes issues identified in code review:\n");
    printf("  ✓ Checks cqe->res for actual I/O results\n");
    printf("  ✓ Uses proper io_uring_cq_advance() pattern\n");
    printf("  ✓ Checks all return values\n");
    printf("  ✓ Prevents resource leaks with proper cleanup\n");
    printf("  ✓ Fixes O(N) lookup with O(1) indexing\n");
    printf("  ✓ Prevents overshooting num_ops\n");
    printf("\nNOTE: Use 'strace -c' to count ACTUAL syscalls,\n");
    printf("      not the manual counters in the original version.\n");
    printf("=================================================================\n\n");
    
    init_test_data();
    
    // Test epoll
    if (test_epoll(num_ops) != 0) {
        fprintf(stderr, "epoll test failed\n");
        return 1;
    }
    
#ifdef HAS_IO_URING
    // Test io_uring
    if (test_io_uring(num_ops) != 0) {
        fprintf(stderr, "io_uring test failed\n");
        return 1;
    }
    
    printf("\n=================================================================\n");
    printf("Both tests completed successfully.\n");
    printf("\nTo see ACTUAL syscall counts, run:\n");
    printf("  strace -c ./test_epoll %d 2>&1 | tail -20\n", num_ops);
    printf("  strace -c ./test_uring %d 2>&1 | tail -20\n", num_ops);
    printf("=================================================================\n");
#else
    printf("\n=================================================================\n");
    printf("io_uring not compiled (use -DHAS_IO_URING -luring)\n");
    printf("=================================================================\n");
#endif
    
    return 0;
}
