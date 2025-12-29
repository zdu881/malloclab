/*
 * mm.c - Malloc Lab allocator
 *
 * Implicit free list allocator with boundary tags:
 * - 8-byte alignment
 * - headers and footers for all blocks
 * - first-fit placement
 * - immediate coalescing
 * - splitting on placement when remainder is large enough
 * - realloc tries in-place growth into next free block when possible
 */
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <string.h>

#include "mm.h"
#include "memlib.h"

/*********************************************************
 * NOTE TO STUDENTS: Before you do anything else, please
 * provide your team information in the following struct.
 ********************************************************/
team_t team = {
    /* Team name */
    "ateam",
    /* First member's full name */
    "Harry Bovik",
    /* First member's email address */
    "bovik@cs.cmu.edu",
    /* Second member's full name (leave blank if none) */
    "",
    /* Second member's email address (leave blank if none) */
    ""
};

/* Basic constants and macros */
#define WSIZE      4            /* word size (bytes) */
#define DSIZE      8            /* double word size (bytes) */
#define CHUNKSIZE  (1 << 12)    /* default heap extension (bytes) */

#define MAX(x, y) ((x) > (y) ? (x) : (y))

/* Pack a size and allocated bit into a word */
#define PACK(size, alloc)  ((size) | (alloc))

/* Read and write a word at address p */
#define GET(p)       (*(unsigned int *)(p))
#define PUT(p, val)  (*(unsigned int *)(p) = (val))

/* Read the size and allocated fields from address p */
#define GET_SIZE(p)   (GET(p) & ~0x7)
#define GET_ALLOC(p)  (GET(p) & 0x1)

/* Given block ptr bp, compute address of its header and footer */
#define HDRP(bp)  ((char *)(bp) - WSIZE)
#define FTRP(bp)  ((char *)(bp) + GET_SIZE(HDRP(bp)) - DSIZE)

/* Given block ptr bp, compute address of next and previous blocks */
#define NEXT_BLKP(bp)  ((char *)(bp) + GET_SIZE(((char *)(bp) - WSIZE)))
#define PREV_BLKP(bp)  ((char *)(bp) - GET_SIZE(((char *)(bp) - DSIZE)))

/* Global pointer to first block */
static char *heap_listp = NULL;

/* Segregated free lists */
#define LISTMAX 16
static void *seg_free_lists[LISTMAX];

/* Limit search work per size class (bounded best-fit) */
#define BEST_FIT_STEPS 8

/* Free list pointer fields live in the payload area of free blocks */
#define PTRSIZE ((size_t)sizeof(void *))
#define MINBLOCK (DSIZE + (2 * PTRSIZE))
#define MINFREE  (((MINBLOCK) + (DSIZE - 1)) & ~0x7)

#define PRED_PTR(bp) ((char *)(bp))
#define SUCC_PTR(bp) ((char *)(bp) + PTRSIZE)
#define PRED(bp) (*(void **)(PRED_PTR(bp)))
#define SUCC(bp) (*(void **)(SUCC_PTR(bp)))

/* Internal helper functions */
static void *extend_heap(size_t words);
static void *coalesce(void *bp);
static void *find_fit(size_t asize);
static void place(void *bp, size_t asize);
static void insert_free(void *bp);
static void remove_free(void *bp);
static int list_index(size_t size);

/* 
 * mm_init - initialize the malloc package.
 */
int mm_init(void)
{
    if ((heap_listp = mem_sbrk(4 * WSIZE)) == (void *)-1)
        return -1;

    PUT(heap_listp, 0);                            /* alignment padding */
    PUT(heap_listp + (1 * WSIZE), PACK(DSIZE, 1)); /* prologue header */
    PUT(heap_listp + (2 * WSIZE), PACK(DSIZE, 1)); /* prologue footer */
    PUT(heap_listp + (3 * WSIZE), PACK(0, 1));     /* epilogue header */
    heap_listp += (2 * WSIZE);

    for (int i = 0; i < LISTMAX; i++)
        seg_free_lists[i] = NULL;

    if (extend_heap(CHUNKSIZE / WSIZE) == NULL)
        return -1;
    return 0;
}

/* 
 * mm_malloc - Allocate a block by incrementing the brk pointer.
 *     Always allocate a block whose size is a multiple of the alignment.
 */
void *mm_malloc(size_t size)
{
    size_t asize;      /* adjusted block size */
    size_t extendsize; /* amount to extend heap if no fit */
    char *bp;

    if (size == 0)
        return NULL;

    /* Adjust block size to include overhead and alignment requirements */
    asize = DSIZE * ((size + DSIZE + (DSIZE - 1)) / DSIZE); /* header+footer = DSIZE */
    if (asize < MINFREE)
        asize = MINFREE;

    /* Search the free list for a fit */
    if ((bp = find_fit(asize)) != NULL) {
        place(bp, asize);
        return bp;
    }

    /* No fit found. Get more memory and place the block */
    extendsize = MAX(asize, CHUNKSIZE);
    if ((bp = extend_heap(extendsize / WSIZE)) == NULL)
        return NULL;
    place(bp, asize);
    return bp;
}

/*
 * mm_free - Freeing a block does nothing.
 */
void mm_free(void *ptr)
{
    if (ptr == NULL)
        return;

    size_t size = GET_SIZE(HDRP(ptr));
    PUT(HDRP(ptr), PACK(size, 0));
    PUT(FTRP(ptr), PACK(size, 0));
    ptr = coalesce(ptr);
    insert_free(ptr);
}

/*
 * mm_realloc - Implemented simply in terms of mm_malloc and mm_free
 */
void *mm_realloc(void *ptr, size_t size)
{
    if (ptr == NULL)
        return mm_malloc(size);
    if (size == 0) {
        mm_free(ptr);
        return NULL;
    }

    size_t asize;
    asize = DSIZE * ((size + DSIZE + (DSIZE - 1)) / DSIZE);
    if (asize < MINFREE)
        asize = MINFREE;

    size_t oldsize = GET_SIZE(HDRP(ptr));

    /* Shrink in place if possible (split if remainder is big enough) */
    if (asize <= oldsize) {
        if (oldsize - asize >= MINFREE) {
            PUT(HDRP(ptr), PACK(asize, 1));
            PUT(FTRP(ptr), PACK(asize, 1));
            void *freebp = NEXT_BLKP(ptr);
            PUT(HDRP(freebp), PACK(oldsize - asize, 0));
            PUT(FTRP(freebp), PACK(oldsize - asize, 0));
            freebp = coalesce(freebp);
            insert_free(freebp);
        }
        return ptr;
    }

    /* Try to grow into next free block */
    void *nextbp = NEXT_BLKP(ptr);
    if (!GET_ALLOC(HDRP(nextbp))) {
        size_t nextsize = GET_SIZE(HDRP(nextbp));
        if (oldsize + nextsize >= asize) {
            remove_free(nextbp);
            size_t combined = oldsize + nextsize;
            PUT(HDRP(ptr), PACK(combined, 1));
            PUT(FTRP(ptr), PACK(combined, 1));
            if (combined - asize >= MINFREE) {
                PUT(HDRP(ptr), PACK(asize, 1));
                PUT(FTRP(ptr), PACK(asize, 1));
                void *freebp = NEXT_BLKP(ptr);
                PUT(HDRP(freebp), PACK(combined - asize, 0));
                PUT(FTRP(freebp), PACK(combined - asize, 0));
                freebp = coalesce(freebp);
                insert_free(freebp);
            }
            return ptr;
        }
    }

    /* If we're at the heap end, try to extend the heap in-place */
    if (GET_SIZE(HDRP(nextbp)) == 0 && GET_ALLOC(HDRP(nextbp))) {
        size_t need = asize - oldsize;
        /* round up to maintain alignment and extend by an even word count */
        size_t bytes = DSIZE * ((need + (DSIZE - 1)) / DSIZE);
        size_t words = (bytes + (WSIZE - 1)) / WSIZE;
        if (words % 2)
            words++;
        bytes = words * WSIZE;

        if (bytes > 0) {
            if ((long)mem_sbrk((int)bytes) != -1) {
                size_t newsize = oldsize + bytes;
                PUT(HDRP(ptr), PACK(newsize, 1));
                PUT(FTRP(ptr), PACK(newsize, 1));
                PUT(HDRP(NEXT_BLKP(ptr)), PACK(0, 1));
                return ptr;
            }
        }
    }

    /* Fallback: allocate-copy-free */
    void *newptr = mm_malloc(size);
    if (newptr == NULL)
        return NULL;

    size_t copySize = oldsize - DSIZE; /* payload size (old block) */
    if (size < copySize)
        copySize = size;
    memcpy(newptr, ptr, copySize);
    mm_free(ptr);
    return newptr;
}

static void *extend_heap(size_t words)
{
    char *bp;
    size_t size;

    /* Allocate an even number of words to maintain alignment */
    size = (words % 2) ? (words + 1) * WSIZE : words * WSIZE;
    if ((long)(bp = mem_sbrk((int)size)) == -1)
        return NULL;

    /* Initialize free block header/footer and the new epilogue header */
    PUT(HDRP(bp), PACK(size, 0));         /* free block header */
    PUT(FTRP(bp), PACK(size, 0));         /* free block footer */
    PUT(HDRP(NEXT_BLKP(bp)), PACK(0, 1)); /* new epilogue header */

    /* Coalesce if the previous block was free, then add to free list */
    bp = coalesce(bp);
    insert_free(bp);
    return bp;
}

static void *coalesce(void *bp)
{
    size_t prev_alloc = GET_ALLOC(FTRP(PREV_BLKP(bp)));
    size_t next_alloc = GET_ALLOC(HDRP(NEXT_BLKP(bp)));
    size_t size = GET_SIZE(HDRP(bp));

    if (prev_alloc && next_alloc) {
        return bp;
    } else if (prev_alloc && !next_alloc) {
        void *nextbp = NEXT_BLKP(bp);
        remove_free(nextbp);
        size += GET_SIZE(HDRP(nextbp));
        PUT(HDRP(bp), PACK(size, 0));
        PUT(FTRP(bp), PACK(size, 0));
        return bp;
    } else if (!prev_alloc && next_alloc) {
        void *prevbp = PREV_BLKP(bp);
        remove_free(prevbp);
        size += GET_SIZE(HDRP(prevbp));
        PUT(FTRP(bp), PACK(size, 0));
        PUT(HDRP(prevbp), PACK(size, 0));
        return prevbp;
    } else {
        void *prevbp = PREV_BLKP(bp);
        void *nextbp = NEXT_BLKP(bp);
        remove_free(prevbp);
        remove_free(nextbp);
        size += GET_SIZE(HDRP(prevbp)) + GET_SIZE(HDRP(nextbp));
        PUT(HDRP(prevbp), PACK(size, 0));
        PUT(FTRP(nextbp), PACK(size, 0));
        return prevbp;
    }
}

static void *find_fit(size_t asize)
{
    int start = list_index(asize);
    for (int i = start; i < LISTMAX; i++) {
        void *bp;
        void *best = NULL;
        size_t best_size = (size_t)-1;
        int steps = 0;

        for (bp = seg_free_lists[i]; bp != NULL && steps < BEST_FIT_STEPS; bp = SUCC(bp)) {
            size_t bsize = GET_SIZE(HDRP(bp));
            if (bsize >= asize) {
                if (bsize == asize)
                    return bp;
                if (bsize < best_size) {
                    best_size = bsize;
                    best = bp;
                }
            }
            steps++;
        }

        if (best != NULL)
            return best;
    }
    return NULL;
}

static void place(void *bp, size_t asize)
{
    size_t csize = GET_SIZE(HDRP(bp));

    remove_free(bp);

    if ((csize - asize) >= MINFREE) {
        PUT(HDRP(bp), PACK(asize, 1));
        PUT(FTRP(bp), PACK(asize, 1));
        void *nextbp = NEXT_BLKP(bp);
        PUT(HDRP(nextbp), PACK(csize - asize, 0));
        PUT(FTRP(nextbp), PACK(csize - asize, 0));
        nextbp = coalesce(nextbp);
        insert_free(nextbp);
    } else {
        PUT(HDRP(bp), PACK(csize, 1));
        PUT(FTRP(bp), PACK(csize, 1));
    }
}

static void insert_free(void *bp)
{
    int idx = list_index(GET_SIZE(HDRP(bp)));
    void *head = seg_free_lists[idx];
    SUCC(bp) = head;
    PRED(bp) = NULL;
    if (head != NULL)
        PRED(head) = bp;
    seg_free_lists[idx] = bp;
}

static void remove_free(void *bp)
{
    if (bp == NULL)
        return;

    int idx = list_index(GET_SIZE(HDRP(bp)));

    if (PRED(bp) != NULL)
        SUCC(PRED(bp)) = SUCC(bp);
    else
        seg_free_lists[idx] = SUCC(bp);

    if (SUCC(bp) != NULL)
        PRED(SUCC(bp)) = PRED(bp);
}

static int list_index(size_t size)
{
    /* Size classes: [16..31],[32..63],[64..127],... (powers of two) */
    int idx = 0;
    size_t s = size;
    s >>= 4; /* normalize by 16 bytes */
    while (idx < (LISTMAX - 1) && s > 1) {
        s >>= 1;
        idx++;
    }
    return idx;
}














