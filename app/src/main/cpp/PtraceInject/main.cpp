#include <stdio.h>
#include <stdlib.h>
#include "PrintLog.h"
#include "PtraceInject.h"

int main(int argc, char *argv[]) {
    LOGI("[+] SharkInject start\n");
    return run_injector_cli(argc, argv);
}
