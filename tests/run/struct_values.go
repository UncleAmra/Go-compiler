package main

import "fmt"

type Inner struct {
	v int
}

type Outer struct {
	name  string
	in    Inner
	ptr   *Inner
	flag  bool
}

var global Outer

func modify(o Outer) Outer {
	o.in.v = 99
	o.name = "copy"
	return o
}

func main() {
	var o Outer
	o.name = "orig"
	o.in.v = 1
	o.ptr = &o.in
	m := modify(o)
	fmt.Println(o.name, o.in.v, m.name, m.in.v)
	o.ptr.v = 5
	fmt.Println(o.in.v, m.ptr.v)

	o2 := o
	o2.in.v = 6
	fmt.Println(o.in.v, o2.in.v)

	global = o
	global.flag = true
	fmt.Println(global.name, global.in, global.flag, o.flag)
	fmt.Println(global.ptr == o.ptr, o.ptr == &o.in)

	var nested Outer
	fmt.Println(nested.in, nested.ptr == nil, len(nested.name))
}
