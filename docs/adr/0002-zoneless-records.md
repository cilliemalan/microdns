# Records are zoneless

Any name can be added through the API without first registering a zone, and there is no SOA/NS at a zone apex. microdns answers authoritatively (AA bit set) for every name: NXDOMAIN for unknown names, NODATA when the name exists but has no records of the queried type. We chose this for the simplest developer experience: a test adds `api.test` and it resolves, with no setup.

## Consequences

This must be revisited before upstream forwarding is built. Without zones, microdns cannot tell "a name in my test domain that has no records" (it should answer NXDOMAIN) from "a name on the internet" (it should forward), so a missing test name would be leaked to the upstream.

Revisited in [ADR 0003](0003-zones-decide-only-what-is-missing.md): zones were added without restricting where records may be added.
