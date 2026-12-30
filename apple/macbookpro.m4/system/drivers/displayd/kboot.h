/* SPDX-License-Identifier: MIT */
#ifndef DISPLAYD_KBoot_H
#define DISPLAYD_KBoot_H
int kboot_set_chosen(const char* name, const char* value);
void kboot_set_quiet(int quiet);
#endif
