`transport`: `log_transport_aux_data_add_nv_pair()` takes a handle instead of a name

The length of the value has to be specified too, or -1 if it is NUL terminated. Get the handle with
`log_msg_get_value_handle()` when the connection is created, not for each message.
