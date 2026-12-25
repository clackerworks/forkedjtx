/* Default compile-time configuration for forkedjtx.
 * Copy to config.h and edit to customize defaults; config file and CLI flags override these.
 */
#ifndef FORKEDJTX_CONFIG_H_
#define FORKEDJTX_CONFIG_H_

#define FORKEDJTX_VERSION             "0.8.0"
#define FORKEDJTX_DEFAULT_CONFIG_REL  "forkedjtx/forkedjtx.conf"
#define FORKEDJTX_DEFAULT_SOCKET      "/tmp/forkedjtxd.sock"
#define FORKEDJTX_DEFAULT_MODE        "FT8"
#define FORKEDJTX_DEFAULT_DEPTH       3
#define FORKEDJTX_DEFAULT_RX_HZ       1500
#define FORKEDJTX_DEFAULT_TX_HZ       1500
#define FORKEDJTX_DEFAULT_NFA         200
#define FORKEDJTX_DEFAULT_NFB         3000
#define FORKEDJTX_DEFAULT_BAUD        4800
#define FORKEDJTX_DEFAULT_POLL        1
#define FORKEDJTX_DEFAULT_IN_DEV      "default"
#define FORKEDJTX_DEFAULT_OUT_DEV     "default"

#endif
