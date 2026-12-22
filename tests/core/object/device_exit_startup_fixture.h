/**************************************************************************/
/*  device_exit_startup_fixture.h                                         */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#ifdef TESTS_ENABLED
#include "core/error/error_list.h"

namespace TestDeviceExitStartup {
// Explicit isolated child options only. Ordinary tests and production have no
// injected failures; this fixture never manufactures successful native facts.
void configure(int p_argc, char **p_argv);
Error consume_begin_error();
void mark(const char *p_event, int p_value = 0);
void test_body_entered();
void test_cleanup_entered();
bool is_fixture_argument(const char *p_argument);
void normal_setup_returned(Error p_error);
void normal_start_entered();
bool observe_configuration_alert(const char *p_message);
bool instance_exhaustion_requested();
bool core_cycle_requested(int p_argc, char **p_argv);
int run_core_cycle();
void replace_core_extension_manager();
#ifdef MACOS_ENABLED
void macos_main_loop_finalize_boundary();
#endif
} //namespace TestDeviceExitStartup
#endif
