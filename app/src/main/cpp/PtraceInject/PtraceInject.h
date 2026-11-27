#pragma once

#ifndef INJECT_PTRACEINJECT_H
#define INJECT_PTRACEINJECT_H

#include <sys/types.h>

int inject_remote_process(pid_t pid, const char *lib_path, const char *function_name,
                          const char *parameter);
int run_injector_cli(int argc, char *argv[]);

#endif // INJECT_PTRACEINJECT_H
