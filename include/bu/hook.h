/*                        H O O K . H
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#ifndef BU_HOOK_H
#define BU_HOOK_H

#include "common.h"

#include "bu/defines.h"


__BEGIN_DECLS

/** @addtogroup bu_hook
 *
 * These routines manage shallow lists of callback functions.  A hook list has
 * no internal synchronization; callers must serialize all operations on a
 * list with bu_hook_call().  Callbacks must not modify the list currently
 * being called.
 *
 */
/** @{ */
/** @file bu/hook.h */


/** Hook callback.  Its return value is ignored. */
typedef int (*bu_hook_t)(void *, void *);

struct bu_hook {
    bu_hook_t hookfunc; /**< function to call */
    void *clientdata; /**< caller-owned data passed to the function */
};


struct bu_hook_list {
    size_t size, capacity;
    struct bu_hook *hooks; /**< hook array */
};
typedef struct bu_hook_list bu_hook_list_t;


/**
 * macro suitable for declaration statement initialization of a
 * bu_hook_list struct.  does not allocate memory.
 */
#define BU_HOOK_LIST_INIT_ZERO { 0, 0, NULL}


/**
 * returns truthfully whether a hook list has allocated storage.
 */
#define BU_HOOK_LIST_IS_INITIALIZED(_p) ((_p)->capacity != 0)


/**
 * Initialize a hook list to empty.
 *
 * The pointer must be non-NULL.  This overwrites the list fields without
 * freeing existing storage, so callers must first use bu_hook_delete_all()
 * when reinitializing an allocated list.
 */
BU_EXPORT extern void bu_hook_list_init(struct bu_hook_list *hlp);


/**
 * Add a hook to the list.
 *
 * The call may provide client data, which is passed as the first argument to
 * func and remains caller-owned.  A NULL function is stored but skipped by
 * bu_hook_call().  Passing a NULL list is a no-op.
 */
BU_EXPORT extern void bu_hook_add(struct bu_hook_list *hlp,
				  bu_hook_t func,
				  void *clientdata);


/**
 * Delete the first matching hook from the list.
 *
 * This removes the first callback and client-data pair registered with
 * bu_hook_add().  Passing a NULL list is a no-op.
 */
BU_EXPORT extern void bu_hook_delete(struct bu_hook_list *hlp,
				     bu_hook_t func,
				     void *clientdata);


/**
 * Call all registered hooks.
 *
 * This invokes callbacks added via bu_hook_add(), passing their client data as
 * the first argument and buf as the second.  Either argument may be NULL.  A
 * NULL list is a no-op.
 */
BU_EXPORT extern void bu_hook_call(struct bu_hook_list *hlp,
				   void *buf);


/**
 * Append shallow copies of all hooks from one list to another.
 *
 * The destination is not cleared.  Functions and client-data pointers remain
 * caller-owned.  NULL lists or identical source and destination lists are
 * no-ops.
 */
BU_EXPORT extern void bu_hook_save_all(struct bu_hook_list *source,
				       struct bu_hook_list *destination);


/**
 * Delete all hooks in a list.
 *
 * This frees only the hook array, not callbacks or client data.  Passing a
 * NULL list is a no-op.
 */
BU_EXPORT extern void bu_hook_delete_all(struct bu_hook_list *hlp);


/**
 * Replace all hooks in a list with shallow copies from another list.
 *
 * all hooks from the 'destination' hook list will be deleted and all
 * hooks in the 'source' list will be copied into the 'destination'
 * list.
 *
 * Functions and client-data pointers remain caller-owned.  NULL lists or
 * identical source and destination lists are no-ops.
 */
BU_EXPORT extern void bu_hook_restore_all(struct bu_hook_list *destination,
					  struct bu_hook_list *source);

/** @} */

__END_DECLS

#endif  /* BU_HOOK_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
