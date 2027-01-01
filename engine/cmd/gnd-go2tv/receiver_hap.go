// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/ed25519"
	"crypto/hkdf"
	"crypto/rand"
	"crypto/sha512"
	"crypto/subtle"
	"fmt"
	"io"
	"math/big"
	"net/http"
	"strconv"
	"sync"
	"time"

	"golang.org/x/crypto/chacha20poly1305"
)

// A receiver identity and the enrolled controllers live only until shutdown.
type hapServer struct {
	parent      *castReceiver
	id          []byte
	priv        ed25519.PrivateKey
	mu          sync.Mutex
	controllers map[string]ed25519.PublicKey
}

func newHAPServer(parent *castReceiver) *hapServer {
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	id := parent.deviceID
	if id == "" {
		id = randomMACString()
	}
	return &hapServer{parent: parent, id: []byte(id), priv: priv, controllers: make(map[string]ed25519.PublicKey)}
}
func (h *hapServer) publicKey() []byte { return h.priv.Public().(ed25519.PublicKey) }

// HTTP/1 requests are handled serially on the same RTSP connection.
type hapSession struct {
	activate func(secret []byte) error
	active   bool
	exchange hapExchange
}
type hapExchange struct {
	deadline               time.Time
	srp                    *hapChallenge
	setupKey               []byte
	client, server, shared []byte
}

type hapFields map[byte][]byte

const (
	hapMethod byte = iota
	hapID
	hapSalt
	hapPublic
	hapProof
	hapEncrypted
	hapState
	hapError
	hapSignature byte = 10
	hapFlags     byte = 19
)

func hapDecode(data []byte) hapFields {
	fields := make(hapFields)
	last := -1
	for len(data) > 0 {
		if len(data) < 2 {
			return nil
		}
		t, n := data[0], int(data[1])
		data = data[2:]
		if _, ok := fields[t]; ok && last != int(t) {
			return nil
		}
		if n > len(data) {
			return nil
		}
		fields[t] = append(fields[t], data[:n]...)
		last = -1
		if n == 255 {
			last = int(t)
		}
		data = data[n:]
	}
	return fields
}
func hapField(tag byte, data []byte) []byte {
	var out []byte
	for {
		n := min(255, len(data))
		out = append(out, tag, byte(n))
		out = append(out, data[:n]...)
		data = data[n:]
		if len(data) == 0 {
			return out
		}
	}
}
func hapJoin(parts ...[]byte) []byte { return bytes.Join(parts, nil) }
func hapReply(seq byte, fields ...[]byte) []byte {
	return append([]byte{hapState, 1, seq}, hapJoin(fields...)...)
}

func (h *hapServer) handle(w http.ResponseWriter, req *http.Request) {
	if req.Method != "POST" {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	s := hapSessionFor(req)
	if s == nil || s.active {
		w.WriteHeader(http.StatusForbidden)
		return
	}
	if req.URL.Path == "/pair-pin-start" {
		s.exchange = hapExchange{}
		w.Header().Set("Content-Length", "0")
		w.WriteHeader(http.StatusOK)
		return
	}
	data, err := io.ReadAll(http.MaxBytesReader(w, req.Body, 8192))
	fields := hapDecode(data)
	if err != nil || len(fields[hapState]) != 1 {
		s.exchange = hapExchange{}
		w.WriteHeader(http.StatusBadRequest)
		return
	}
	seq := fields[hapState][0]
	if seq == 1 || time.Now().After(s.exchange.deadline) {
		s.exchange = hapExchange{deadline: time.Now().Add(2 * time.Minute)}
	}
	var reply, secret []byte
	switch req.URL.Path {
	case "/pair-setup":
		reply, secret = h.setup(&s.exchange, seq, fields, req.Header.Get("X-Apple-HKP") == "4")
	case "/pair-verify":
		reply, secret = h.verify(&s.exchange, seq, fields)
	}
	if reply == nil || (secret != nil && s.activate == nil) {
		s.exchange = hapExchange{}
		reply = hapReply(seq+1, hapField(hapError, []byte{2}))
		secret = nil
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.Itoa(len(reply)))
	if _, err = w.Write(reply); err != nil {
		return
	}
	if secret != nil {
		s.exchange = hapExchange{}
		s.active = true
		if err = http.NewResponseController(w).Flush(); err != nil || s.activate(secret) != nil {
			h.parent.emitLog("airplay", "Échec de l’activation du canal HAP")
			panic(http.ErrAbortHandler)
		}
	}
}

// RFC 5054 3072-bit group with HAP's SHA-512 proof encoding.
var hapN, _ = new(big.Int).SetString(""+
	"FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"+
	"020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"+
	"4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"+
	"EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"+
	"98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB"+
	"9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"+
	"E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF695581718"+
	"3995497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33"+
	"A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"+
	"ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864"+
	"D87602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E2"+
	"08E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF", 16)
var hapG = big.NewInt(5)

type hapChallenge struct {
	salt                      []byte
	private, public, verifier *big.Int
	transient                 bool
}

func hapHash(parts ...[]byte) []byte {
	sum := sha512.Sum512(hapJoin(parts...))
	return sum[:]
}
func hapInt(data []byte) *big.Int   { return new(big.Int).SetBytes(data) }
func hapPad(v *big.Int) []byte      { return v.FillBytes(make([]byte, 384)) }
func hapPow(a, b *big.Int) *big.Int { return new(big.Int).Exp(a, b, hapN) }
func newHAPChallenge(pin string, transient bool) *hapChallenge {
	salt := make([]byte, 16)
	secret := make([]byte, 32)
	rand.Read(salt)
	rand.Read(secret)
	b := hapInt(secret)
	x := hapInt(hapHash(salt, hapHash([]byte("Pair-Setup:"+pin))))
	v := hapPow(hapG, x)
	k := hapInt(hapHash(hapN.Bytes(), hapPad(hapG)))
	pub := new(big.Int).Mul(k, v)
	pub.Add(pub, hapPow(hapG, b)).Mod(pub, hapN)
	return &hapChallenge{salt, b, pub, v, transient}
}
func (c *hapChallenge) check(raw, proof []byte) ([]byte, []byte) {
	if len(raw) > 384 || len(proof) != 64 {
		return nil, nil
	}
	a := hapInt(raw)
	if a.Sign() == 0 || a.Cmp(hapN) >= 0 {
		return nil, nil
	}
	u := hapInt(hapHash(hapPad(a), hapPad(c.public)))
	if u.Sign() == 0 {
		return nil, nil
	}
	base := new(big.Int).Mul(a, hapPow(c.verifier, u))
	k := hapHash(hapPow(base, c.private).Bytes())
	mask := new(big.Int).Xor(hapInt(hapHash(hapN.Bytes())), hapInt(hapHash(hapG.Bytes())))
	want := hapHash(mask.Bytes(), hapInt(hapHash([]byte("Pair-Setup"))).Bytes(), c.salt, a.Bytes(), c.public.Bytes(), k)
	if subtle.ConstantTimeCompare(want, proof) != 1 {
		return nil, nil
	}
	return k, hapHash(a.Bytes(), want, k)
}
func hapDerive(secret []byte, label string) []byte {
	key, _ := hkdf.Key(sha512.New, secret, []byte(label+"-Salt"), label+"-Info", 32)
	return key
}
func hapCipher(secret []byte, label string) cipher.AEAD {
	aead, _ := chacha20poly1305.New(hapDerive(secret, label+"-Encrypt"))
	return aead
}
func hapNonce(label string) []byte { return append(make([]byte, 4), label...) }

func (h *hapServer) setup(x *hapExchange, seq byte, f hapFields, transient bool) ([]byte, []byte) {
	switch seq {
	case 1:
		if !bytes.Equal(f[hapMethod], []byte{0}) {
			return nil, nil
		}
		if flags := f[hapFlags]; len(flags) > 0 && flags[0]&0x10 != 0 {
			transient = true
		}
		pin := "3939"
		if !transient {
			n, err := rand.Int(rand.Reader, big.NewInt(10000))
			if err != nil {
				return nil, nil
			}
			pin = fmt.Sprintf("%04d", n.Int64())
			if h.parent.emit != nil {
				h.parent.emit(message{"v": 1, "event": "airplay_pin", "pin": pin})
			}
		}
		x.srp = newHAPChallenge(pin, transient)
		return hapReply(2, hapField(hapSalt, x.srp.salt), hapField(hapPublic, hapPad(x.srp.public))), nil
	case 3:
		c := x.srp
		x.srp = nil
		if c == nil {
			return nil, nil
		}
		key, proof := c.check(f[hapPublic], f[hapProof])
		if key == nil {
			return nil, nil
		}
		reply := hapReply(4, hapField(hapProof, proof))
		if c.transient {
			return reply, key
		}
		x.setupKey = key
		return reply, nil
	case 5:
		key := x.setupKey
		x.setupKey = nil
		if key == nil {
			return nil, nil
		}
		aead := hapCipher(key, "Pair-Setup")
		raw, err := aead.Open(nil, hapNonce("PS-Msg05"), f[hapEncrypted], nil)
		if err != nil {
			return nil, nil
		}
		client := hapDecode(raw)
		id, pub := client[hapID], client[hapPublic]
		msg := hapJoin(hapDerive(key, "Pair-Setup-Controller-Sign"), id, pub)
		if len(id) == 0 || len(id) > 128 || len(pub) != ed25519.PublicKeySize || !ed25519.Verify(pub, msg, client[hapSignature]) {
			return nil, nil
		}
		h.mu.Lock()
		old := h.controllers[string(id)]
		allowed := (old == nil && len(h.controllers) < 64) || bytes.Equal(old, pub)
		if allowed {
			h.controllers[string(id)] = pub
		}
		h.mu.Unlock()
		if !allowed {
			return nil, nil
		}
		pk := h.publicKey()
		sig := ed25519.Sign(h.priv, hapJoin(hapDerive(key, "Pair-Setup-Accessory-Sign"), h.id, pk))
		plain := hapJoin(hapField(hapID, h.id), hapField(hapPublic, pk), hapField(hapSignature, sig))
		return hapReply(6, hapField(hapEncrypted, aead.Seal(nil, hapNonce("PS-Msg06"), plain, nil))), nil
	}
	return nil, nil
}
func (h *hapServer) verify(x *hapExchange, seq byte, f hapFields) ([]byte, []byte) {
	switch seq {
	case 1:
		curve := ecdh.X25519()
		peer, err := curve.NewPublicKey(f[hapPublic])
		if err != nil {
			return nil, nil
		}
		local, err := curve.GenerateKey(rand.Reader)
		if err != nil {
			return nil, nil
		}
		shared, err := local.ECDH(peer)
		if err != nil {
			return nil, nil
		}
		x.client, x.server, x.shared = peer.Bytes(), local.PublicKey().Bytes(), shared
		sig := ed25519.Sign(h.priv, hapJoin(x.server, h.id, x.client))
		plain := hapJoin(hapField(hapID, h.id), hapField(hapSignature, sig))
		sealed := hapCipher(shared, "Pair-Verify").Seal(nil, hapNonce("PV-Msg02"), plain, nil)
		return hapReply(2, hapField(hapPublic, x.server), hapField(hapEncrypted, sealed)), nil
	case 3:
		if x.shared == nil {
			return nil, nil
		}
		raw, err := hapCipher(x.shared, "Pair-Verify").Open(nil, hapNonce("PV-Msg03"), f[hapEncrypted], nil)
		if err != nil {
			return nil, nil
		}
		client := hapDecode(raw)
		id := client[hapID]
		h.mu.Lock()
		pub := h.controllers[string(id)]
		h.mu.Unlock()
		if pub == nil || !ed25519.Verify(pub, hapJoin(x.client, id, x.server), client[hapSignature]) {
			return nil, nil
		}
		return hapReply(4), x.shared
	}
	return nil, nil
}
