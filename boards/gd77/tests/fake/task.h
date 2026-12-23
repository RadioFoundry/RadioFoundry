// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for task.h, for gd77RadioTest
#ifndef FAKE_TASK_H
#define FAKE_TASK_H

#define taskSCHEDULER_RUNNING		2
#define xTaskGetSchedulerState()	taskSCHEDULER_RUNNING

#endif
