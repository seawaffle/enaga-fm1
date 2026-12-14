/* SPDX-License-Identifier: GPL-3.0-only */
/* <assert.h> for a firmware that has one: the FM-1's builds are freestanding, its asserts off */
#pragma once
#define assert(x) ((void)0)
#ifndef static_assert
#define static_assert _Static_assert
#endif
