#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <npk/r8169.h>

int main(void) {
    const npk_r8169_xid_profile_t *profile = r8169_classify_xid(0x380U);
    assert(profile != NULL);
    assert(profile->mask == 0x7c8U);
    assert(profile->value == 0x380U);
    assert(profile->mac_version == 17U);
    assert(profile->model[0] == 'R');

    /* Bits excluded by the upstream family mask do not change the family. */
    assert(r8169_classify_xid(0x381U) == profile);
    assert(r8169_classify_xid(0x382U) == profile);

    /* Unknown/newer families are not accidentally claimed. */
    assert(r8169_classify_xid(0x300U) == NULL);
    assert(r8169_classify_xid(0x541U) == NULL); /* RTL8168H */
    assert(r8169_classify_xid(0x28aU) == NULL); /* RTL8168DP */
    assert(r8169_classify_xid(0x609U) == NULL); /* RTL8125A */
    assert(r8169_classify_xid(0x7c8U) == NULL); /* extended/unknown */

    char status[160];
    ssize_t status_bytes = r8169_status_snapshot(status, sizeof(status) - 1U);
    assert(status_bytes > 0);
    status[status_bytes] = '\0';
    assert(strstr(status, "Realtek RTL816x discovery") != NULL);
    assert(strstr(status, "No Realtek 8161/8168/8169 device found") != NULL);
    assert(r8169_status_snapshot(status, 8U) == -28);
    assert(r8169_status_snapshot(NULL, sizeof(status)) == -14);

    puts("R8169_XID_TESTS passed");
    return 0;
}
