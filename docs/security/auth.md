# Authentication Helpers

## Overview

The authentication subsystem connects application-defined user storage with Blue-Bird session management.

The module intentionally does not own user accounts.

Applications remain responsible for:

- user storage
- credential lookup
- user repositories

---

# Public Header

```c
#include <blue-bird/security/auth.h>
```

---

# Authentication Model

Authentication follows:

```txt
username/password
    ↓
application verification
    ↓
session creation
```

The security module validates authentication results and manages sessions.

---

# Storage Independence

Authentication is intentionally storage-agnostic.

The security module does not require:

- databases
- repositories
- SQLite
- files

Applications provide verification callbacks while the module manages session creation and destruction.

---

# Login Flow

Conceptually:

```txt
credentials
    ↓
verify callback
    ↓
session created
```

Successful authentication returns a valid session.

---

# Logout Flow

Conceptually:

```txt
session id
    ↓
destroy session
```

After logout, the session is no longer valid.

---

# Future Evolution

[security policy codegen](../tools/security-policy-codegen.md) generates
role/permission evaluation and guarded resource routes using the existing
session API and application-owned role membership. It does not add a role
store or a new authentication mechanism.

Potential future additions include:

- authentication middleware
- JWT authentication
- OAuth integrations
- OpenID Connect
- runtime permission and role storage APIs
- multi-factor authentication

These features are expected to build on the existing authentication abstractions.
