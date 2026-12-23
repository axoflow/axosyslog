`arrow-flight()`: Added the `auth(tls())` option for TLS and mutual TLS connections.

```
arrow-flight(
  url("flight.example.com:8815")
  auth(
    tls(
      ca-file("/path/to/ca.pem")
      cert-file("/path/to/client.pem")
      key-file("/path/to/client.key")
    )
  )
  path("logs")
  schema("message" STRING => $MSG)
);
```
