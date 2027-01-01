// SPDX-License-Identifier: GPL-3.0-or-later
package airplay

import (
	"context"
	"net"
)

func QASetup(ctx context.Context, c net.Conn, pin chan string) (Credentials, error) {
	r := newRTSPConn(c)
	if err := pinStart(ctx, r, hkpPIN, DefaultPairingName); err != nil {
		return Credentials{}, err
	}
	t, err := postTLV(ctx, r, hkpPIN, DefaultPairingName, "/pair-setup", tlvItem{tlvMethod, []byte{0}}, tlvItem{tlvSeqNo, []byte{1}})
	if err != nil {
		return Credentials{}, err
	}
	p := Pairing{Name: DefaultPairingName, conn: r, salt: t[tlvSalt], pubB: t[tlvPublicKey]}
	select {
	case x := <-pin:
		return p.Finish(ctx, x)
	case <-ctx.Done():
		return Credentials{}, ctx.Err()
	}
}
func QAAuth(ctx context.Context, c net.Conn, cr *Credentials) ([]byte, error) {
	r := newRTSPConn(c)
	if cr == nil {
		return pairTransient(ctx, r, "")
	}
	return pairVerify(ctx, r, *cr)
}
