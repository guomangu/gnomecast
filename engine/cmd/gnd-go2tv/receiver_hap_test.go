// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"crypto/hkdf"
	"crypto/sha512"
	"encoding/binary"
	"io"
	"math/big"
	"net"
	"net/http/httptest"
	"testing"
	"time"

	"golang.org/x/crypto/chacha20poly1305"
)

// Construct the controller's wire representation independently of hapChannel.
func controllerRecords(t *testing.T, secret []byte, channel, mode string, p []byte) []byte {
	t.Helper()
	key, err := hkdf.Key(sha512.New, secret, []byte(channel+"-Salt"), channel+"-"+mode+"-Encryption-Key", 32)
	if err != nil {
		t.Fatal(err)
	}
	box, err := chacha20poly1305.New(key)
	if err != nil {
		t.Fatal(err)
	}
	var wire []byte
	for i := 0; len(p) > 0; i++ {
		n := min(len(p), 1024)
		header := binary.LittleEndian.AppendUint16(nil, uint16(n))
		nonce := binary.LittleEndian.AppendUint64(make([]byte, 4), uint64(i))
		wire = append(wire, header...)
		wire = box.Seal(wire, nonce, p[:n], header)
		p = p[n:]
	}
	return wire
}

func TestHAPChannels(t *testing.T) {
	secret := bytes.Repeat([]byte{42}, 64)
	plain := bytes.Repeat([]byte("RTSP/1.0"), 321)
	for _, tc := range []struct {
		name, in, out string
		open          func(net.Conn, []byte) (net.Conn, error)
	}{{"Control", "Write", "Read", newHAPConn}, {"Events", "Read", "Write", newHAPEventConn}} {
		t.Run(tc.name, func(t *testing.T) {
			peer, raw := net.Pipe()
			defer peer.Close()
			defer raw.Close()
			raw.SetDeadline(time.Now().Add(3 * time.Second))
			conn, err := tc.open(raw, secret)
			if err != nil {
				t.Fatal(err)
			}
			wire := controllerRecords(t, secret, tc.name, tc.in, plain)
			go peer.Write(wire)
			buf := make([]byte, len(plain))
			for start := 0; start < len(buf); start += 17 {
				if _, err := io.ReadFull(conn, buf[start:min(start+17, len(buf))]); err != nil {
					t.Fatal(err)
				}
			}
			if !bytes.Equal(buf, plain) {
				t.Fatal("controller plaintext mismatch")
			}
			want := controllerRecords(t, secret, tc.name, tc.out, plain)
			done := make(chan error, 1)
			go func() { _, err := conn.Write(plain); done <- err }()
			got := make([]byte, len(want))
			peer.SetReadDeadline(time.Now().Add(3 * time.Second))
			if _, err := io.ReadFull(peer, got); err != nil {
				t.Fatal(err)
			}
			if err := <-done; err != nil {
				t.Fatal(err)
			}
			if !bytes.Equal(got, want) {
				t.Fatal("server records mismatch")
			}
		})
	}
}

func TestHAPRejectInvalidRecord(t *testing.T) {
	for _, data := range [][]byte{{1, 4}, make([]byte, 18), {2, 0, 1}} {
		peer, raw := net.Pipe()
		conn, err := newHAPConn(raw, make([]byte, 32))
		if err != nil {
			t.Fatal(err)
		}
		raw.SetDeadline(time.Now().Add(3 * time.Second))
		go func() { defer peer.Close(); peer.Write(data) }()
		if n, err := conn.Read(make([]byte, 8)); err == nil || n != 0 {
			t.Fatalf("invalid record read %d, %v", n, err)
		}
		conn.Close()
	}
}

// Match the Go2TV client convention: pad N-group values for k and u only.
func transientClientProof(t *testing.T, salt, pub []byte) (A, proof, expected, key []byte) {
	t.Helper()
	N, g := hapN, big.NewInt(5)
	if N.BitLen() != 3072 || len(salt) != 16 || len(pub) == 0 {
		t.Fatal("unexpected SRP parameters")
	}
	hash := func(parts ...[]byte) []byte {
		digest := sha512.Sum512(bytes.Join(parts, nil))
		return digest[:]
	}
	number := func(b []byte) *big.Int { return new(big.Int).SetBytes(b) }
	pad := func(v *big.Int) []byte { return v.FillBytes(make([]byte, 384)) }
	pow := func(base, exponent *big.Int) *big.Int { return new(big.Int).Exp(base, exponent, N) }
	a := number(bytes.Repeat([]byte{0x5a}, 32))
	public := pow(g, a)
	A = public.Bytes()
	B := number(pub)
	k := number(hash(N.Bytes(), pad(g)))
	u := number(hash(pad(public), pad(B)))
	x := number(hash(salt, hash([]byte("Pair-Setup:3939"))))
	base := new(big.Int).Sub(B, new(big.Int).Mul(k, pow(g, x)))
	exponent := new(big.Int).Add(a, new(big.Int).Mul(x, u))
	key = hash(pow(base, exponent).Bytes())
	mask := new(big.Int).Xor(number(hash(N.Bytes())), number(hash(g.Bytes())))
	proof = hash(mask.Bytes(), number(hash([]byte("Pair-Setup"))).Bytes(), salt, A, B.Bytes(), key)
	expected = hash(A, proof, key)
	return
}

func TestHAPTransient(t *testing.T) {
	for _, bad := range []bool{false, true} {
		h := newHAPServer(&castReceiver{emit: func(message) {}})
		var secret []byte
		session := &hapSession{activate: func(k []byte) error { secret = bytes.Clone(k); return nil }}
		exchange := func(body []byte, state byte) map[byte][]byte {
			t.Helper()
			req := httptest.NewRequest("POST", "/pair-setup", bytes.NewReader(body))
			req.Header.Set("X-Apple-HKP", "4")
			req.Header.Set("Content-Type", "application/octet-stream")
			w := httptest.NewRecorder()
			h.handle(w, withHAPSession(req, session))
			if w.Code != 200 {
				t.Fatalf("M%d status %d", state, w.Code)
			}
			result := map[byte][]byte{}
			for b := w.Body.Bytes(); len(b) > 0; {
				if len(b) < 2 || int(b[1])+2 > len(b) {
					t.Fatal("truncated TLV")
				}
				end := 2 + int(b[1])
				result[b[0]] = append(result[b[0]], b[2:end]...)
				b = b[end:]
			}
			if !bytes.Equal(result[6], []byte{state}) {
				t.Fatalf("missing state M%d", state)
			}
			return result
		}
		challenge := exchange([]byte{0, 1, 0, 6, 1, 1, 19, 1, 16}, 2)
		if len(secret) > 0 {
			t.Fatal("premature activation")
		}
		A, proof, expected, key := transientClientProof(t, challenge[2], challenge[3])
		if bad {
			proof[0] ^= 1
		}
		body := []byte{6, 1, 3}
		for len(A) > 0 {
			n := min(255, len(A))
			body = append(body, 3, byte(n))
			body = append(body, A[:n]...)
			A = A[n:]
		}
		result := exchange(append(append(body, 4, 64), proof...), 4)
		if bad {
			if len(result[7]) == 0 || len(secret) != 0 {
				t.Fatal("bad proof did not fail closed")
			}
		} else if !bytes.Equal(result[4], expected) || !bytes.Equal(secret, key) {
			t.Fatal("M4 proof or transient key mismatch")
		}
	}
}
