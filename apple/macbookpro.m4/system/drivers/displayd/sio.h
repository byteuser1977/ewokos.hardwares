/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DISPLAYD_SIO_H
#define DISPLAYD_SIO_H
int sio_probe(void);
int sio_configure_channel(unsigned int ch, unsigned int datashape);
int sio_issue(unsigned int ch, unsigned int slot);
void sio_poll(void);
int sio_dp_open(unsigned int ch);
int sio_dp_write(const void* data, unsigned int len);
int sio_dp_pending(void);
int sio_dp_service(void);
int sio_dp_stop(void);
int sio_dp_is_active(void);
#endif
