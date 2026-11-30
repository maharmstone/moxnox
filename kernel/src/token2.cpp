module token;

import nt;

extern "C"
nt_status NtCreateToken(HANDLE* /*token_handle*/, ACCESS_MASK /*desired_access*/,
                        const OBJECT_ATTRIBUTES* /*object_attributes*/,
                        TOKEN_TYPE /*type*/, const LUID* /*us_auth_id*/,
                        const LARGE_INTEGER* /*us_exp_time*/,
                        const TOKEN_USER* /*us_user*/, const TOKEN_GROUPS* /*us_groups*/,
                        const TOKEN_PRIVILEGES* /*us_privileges*/,
                        const TOKEN_OWNER* /*us_owner*/,
                        const TOKEN_PRIMARY_GROUP* /*us_primary_group*/,
                        const TOKEN_DEFAULT_DACL* /*us_default_dacl*/,
                        const TOKEN_SOURCE* /*us_source*/) {
    // FIXME

    return nt_status::NOT_IMPLEMENTED;
}
