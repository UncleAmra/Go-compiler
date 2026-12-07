// ERROR 7: (no value) used as value
package main

func f() {
}

func main() {
	x := f()
	_ = x
}
