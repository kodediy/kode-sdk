/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file stage_support.h
 * @brief A stage's node blocks and its engine's shared masks, read for the
 *        cases that check them.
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

/**
 * @brief The entries of an engine's shared mask table of a kind.
 * @param e    The engine.
 * @param kind The kind.
 * @return How many hold it.
 */
static inline uint32_t stage_support_shapes(const kode_stages_t *e, kode_stage_shape_kind_t kind)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < KODE_STAGE_SHAPES_MAX; i++ )
    {
        if ( kind == e->shape[i].kind )
        {
            n++;
        }
    }
    return n;
}

#endif /* STAGE_SUPPORT_H_ */
