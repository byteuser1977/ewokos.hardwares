#ifndef DGX_SPARK_MACHINE_CONF_H
#define DGX_SPARK_MACHINE_CONF_H

#include "dgx_spark.h"

/* Kernel-only board constants (the shared /sbin/init asks libbsp's
 * bsp_init_driver_dir() at runtime instead of compiling this in). */
#define INIT_DRIVER_DIR "dgx.spark"
#define INIT_EARLY_PCIE_OWNER 0

#endif
