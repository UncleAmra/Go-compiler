package main

import "fmt"

var calls int

func t(v bool) bool {
	calls++
	return v
}

func main() {
	p := new(int)
	p = nil
	if p != nil && *p > 0 {
		fmt.Println("unreachable")
	}
	r := t(false) && t(true)
	fmt.Println(r, calls)
	r = t(true) || t(true)
	fmt.Println(r, calls)
	r = t(true) && t(false) || t(true)
	fmt.Println(r, calls)
	r = !t(false)
	fmt.Println(r, calls)
}
