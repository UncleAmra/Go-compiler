package main

import "fmt"

type T struct {
	a int
	s string
	b bool
	p *T
}

func main() {
	var t T
	t.a = 1
	t.s = "x"
	fmt.Println(t)
	fmt.Println(&t == nil, t.p)
	var nilp *T
	fmt.Println(nilp)
	fmt.Print("a", "b", 1, 2, "c", 3, true, "\n")
	fmt.Print(1, 2, "\n")
	println("builtin", 1, true, "x")
	print("no", "spaces", 1, 2, "\n")
	fmt.Println()
	fmt.Println("")
}
