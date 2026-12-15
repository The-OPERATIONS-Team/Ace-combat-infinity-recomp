#ifndef ACI_RPCN_PASSWORD_H
#define ACI_RPCN_PASSWORD_H

enum { RPCN_PASSWORD_SIZE = 65 };

void rpcn_derive_password(const char* password, char derived[RPCN_PASSWORD_SIZE]);

#endif
