/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file stage_support.h
 * @brief A stage's node blocks, read for the cases that check them.
 */
#ifndef STAGE_SUPPORT_H_
#define STAGE_SUPPORT_H_

#include <stddef.h>
#include <stdint.h>

#include "kode_stage_int.h"

/**
 * @brief The block a node is drawn from, when it has one.
 * @param s    The stage.
 * @param node The node.
 * @return Its pixels; NULL when the node has none, or names nothing.
 */
static inline const void *stage_support_block(const kode_stage_t *s, uint32_t node)
{
    const void *px = NULL;

    if ( (NULL != s) && (KSTAGE_NODE_NONE != node) )
    {
        for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && (NULL == px); i++ )
        {
            if ( node == s->block[i].node )
            {
                px = s->block[i].px;
            }
        }
    }
    return px;
}

#endif /* STAGE_SUPPORT_H_ */
