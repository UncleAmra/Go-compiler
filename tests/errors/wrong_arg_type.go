// ERROR 8: cannot use "s" (type string) as int value in argument to f
package main

func f(a int) {
}

func main() {
	f("s")
}
