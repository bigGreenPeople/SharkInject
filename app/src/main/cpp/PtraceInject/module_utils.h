#pragma once

#ifndef ANDROIDINJECT_MODULE_UTILS_H
#define ANDROIDINJECT_MODULE_UTILS_H

#include <sys/types.h>
#include <stdbool.h>

void *get_module_base_addr(pid_t pid, const char *module_name);
void *get_remote_func_addr(pid_t pid, const char *module_name, void *local_func_addr);
pid_t find_pid_by_name(const char *process_name);
bool get_pid_by_name(pid_t *pid, const char *task_name);
int set_selinux_context(const char *path, const char *context);
bool get_app_start_activity(const char *pkg_name, char *start_activity_name, size_t max_len);
bool start_app(const char *pkg_name);

#endif // ANDROIDINJECT_MODULE_UTILS_H
