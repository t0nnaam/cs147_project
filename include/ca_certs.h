#pragma once

// Root CA certificate used to VERIFY the MQTT broker.
//
// TODO(fill in): replace the placeholder with the PEM of the root CA that signed your EMQX
// deployment's certificate chain (the Lab 6 starter used DigiCert Global Root G2: confirm
// that yours does too). While the word PASTE is still in here, the firmware refuses to
// connect instead of falling back to an unverified link.

static const char ROOT_CA_PEM[] = R"PEM(
-----BEGIN CERTIFICATE-----
PASTE_ROOT_CA_HERE
-----END CERTIFICATE-----
)PEM";
