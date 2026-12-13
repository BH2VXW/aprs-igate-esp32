/*
 * tls_cert.h - the self-signed certificate of the configuration page.
 *
 * See tools/make_tls_cert.py for how the file is produced and why the
 * gateway serves HTTPS at all.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* The PEM encoded server certificate. */
extern const char kTlsCertificate[];

/* The PEM encoded private key (PKCS#1). */
extern const char kTlsPrivateKey[];

/* The same certificate in DER form, for a phone that wants to install and
 * trust it. */
extern const unsigned char kTlsCertificateDer[];
extern const unsigned int kTlsCertificateDerLen;

#ifdef __cplusplus
}
#endif
