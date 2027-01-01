// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"crypto/cipher"
	"crypto/hkdf"
	"crypto/sha512"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"sync"

	"golang.org/x/crypto/chacha20poly1305"
)

// The controller writes control requests, but reads events from the accessory.
func newHAPConn(conn net.Conn, secret []byte) (net.Conn, error) {
	return newHAPChannel(conn, secret, "Control", "Write", "Read")
}

func newHAPEventConn(conn net.Conn, secret []byte) (net.Conn, error) {
	return newHAPChannel(conn, secret, "Events", "Read", "Write")
}

type hapChannel struct {
	net.Conn
	rx, tx    hapDirection
	remaining []byte
}

type hapDirection struct {
	sync.Mutex
	cipher.AEAD
	serial uint64
}

func newHAPChannel(conn net.Conn, secret []byte, channel, read, write string) (net.Conn, error) {
	if len(secret) == 0 {
		return nil, errors.New("empty HAP secret")
	}
	c := &hapChannel{Conn: conn}
	for d, mode := range map[*hapDirection]string{&c.rx: read, &c.tx: write} {
		key, err := hkdf.Key(sha512.New, secret, []byte(channel+"-Salt"), channel+"-"+mode+"-Encryption-Key", chacha20poly1305.KeySize)
		if err != nil {
			return nil, err
		}
		d.AEAD, err = chacha20poly1305.New(key)
		clear(key)
		if err != nil {
			return nil, err
		}
	}
	return c, nil
}

func (d *hapDirection) nextNonce() []byte {
	var nonce [chacha20poly1305.NonceSize]byte
	binary.LittleEndian.PutUint64(nonce[4:], d.serial)
	d.serial++
	return nonce[:]
}

const hapRecordLimit = 1024

func (c *hapChannel) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	c.rx.Lock()
	defer c.rx.Unlock()
	for len(c.remaining) == 0 {
		var header [2]byte
		n, err := io.ReadFull(c.Conn, header[:])
		if err != nil {
			// An idle deadline before the first byte leaves framing intact.
			if n != 0 {
				c.Close()
			}
			return 0, err
		}
		size := int(binary.LittleEndian.Uint16(header[:]))
		if size > hapRecordLimit {
			c.Close()
			return 0, errors.New("oversized HAP record")
		}
		body := make([]byte, size+c.rx.Overhead())
		if _, err = io.ReadFull(c.Conn, body); err != nil {
			c.Close()
			if err == io.EOF {
				err = io.ErrUnexpectedEOF
			}
			return 0, err
		}
		c.remaining, err = c.rx.Open(body[:0], c.rx.nextNonce(), body, header[:])
		if err != nil {
			c.Close()
			return 0, err
		}
	}
	n := copy(p, c.remaining)
	c.remaining = c.remaining[n:]
	return n, nil
}

func (c *hapChannel) Write(p []byte) (int, error) {
	c.tx.Lock()
	defer c.tx.Unlock()
	sent := 0
	for len(p) > 0 {
		size := min(len(p), hapRecordLimit)
		record := make([]byte, 2, 2+size+c.tx.Overhead())
		binary.LittleEndian.PutUint16(record, uint16(size))
		record = c.tx.Seal(record, c.tx.nextNonce(), p[:size], record)
		n, err := c.Conn.Write(record)
		if n != len(record) && err == nil {
			err = io.ErrShortWrite
		}
		if err != nil {
			// A partially written record cannot be retried with the next nonce.
			c.Close()
			return sent, err
		}
		sent += size
		p = p[size:]
	}
	return sent, nil
}
