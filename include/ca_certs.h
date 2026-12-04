#pragma once

// ============================================================================
// Root CA certificates used to VERIFY the MQTT broker (net.setCACert).
//
// TODO(fill in): paste the PEM of the root CA that signed your EMQX deployment's
// certificate chain into ROOT_CA_PEM. The Lab 6 starter used DigiCert Global Root G2;
// confirm that this is the one your own deployment uses (EMQX console -> deployment
// overview, or inspect the chain with `openssl s_client -connect <host>:8883 -showcerts`).
//
// While a PEM still contains the word PASTE, the firmware REFUSES to connect: it never
// falls back to an unverified connection.
// ============================================================================

static const char ROOT_CA_PEM[] PROGMEM = R"PEM(
-----BEGIN CERTIFICATE-----
PASTE_ROOT_CA_HERE
-----END CERTIFICATE-----
)PEM";

// Security Review demo ("CA WRONG" console command): a root that did NOT sign the broker's
// chain, so the TLS handshake MUST fail. Any other valid root works.
// TODO(fill in): e.g. ISRG Root X1.
static const char WRONG_CA_PEM[] PROGMEM = R"PEM(
-----BEGIN CERTIFICATE-----
PASTE_WRONG_CA_HERE
-----END CERTIFICATE-----
)PEM";
