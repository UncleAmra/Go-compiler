// ERROR 5: cannot use value of type bool as int value in return statement
package main

func f() int {
	return true
}

func main() {
	f()
}
