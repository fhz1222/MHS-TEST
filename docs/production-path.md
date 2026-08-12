# MHS production path

MHS is frozen for simplification. The supported runtime path is:

```text
Host API -> Kernel -> PostgreSQL transaction + VDA5050 outbox
                    -> Open-RMF navigation intents
outbox worker -> MQTT -> AMR -> VDA5050 state -> Kernel
```

Map changes are a control-plane path:

```text
Map Studio -> validate -> immutable draft -> compile -> publish
           -> maintenance window -> activate -> reload/verify -> close
```

Only these reliability mechanisms are architectural requirements:

- PostgreSQL transactions for aggregate state changes.
- Transactional outbox with at-least-once delivery.
- Idempotency identities for externally retryable commands.
- Order, vehicle, VDA5050 sequence, map identity and generation fences.

New product features are frozen. Refactors must reduce or preserve total code
size. `make code-budget` rejects a change adding 500 or more lines unless
`CODE_BUDGET_JUSTIFICATION` explains why deletion or reuse cannot achieve the
same result.
